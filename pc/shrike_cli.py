#!/usr/bin/env python3
"""
Shrike-Fi Logic Analyzer — Lightweight PC-Side Swiss-Army CLI
Offloads all heavy compute (RLE expansion, timing/frequency metrology,
UART/SPI/I2C protocol decoding, waveform rendering, and .sr/.vcd/.csv export)
to the PC while keeping the Shrike-Fi FPGA + ESP32-S3 ultra-thin and fast.

Dependencies: Python 3 stdlib + pyserial
"""

import argparse
import io
import os
import struct
import subprocess
import sys
import tempfile
import time
import zipfile
from typing import List, Optional, Tuple

import serial


SUMP_BASE_CLK_HZ = 100_000_000  # libsigrok OLS standard 100 MHz divider clock
FPGA_BASE_CLK_HZ = 20_000_000   # 20 MHz SLG_PLL clock (strict RCworst closure)
MAX_RAM_BYTES = 256


class ShrikeDevice:
    def __init__(self, port: str, baud: int = 115200, timeout: float = 2.0):
        self.ser = serial.Serial(port, baud, timeout=timeout)
        self.ser.reset_input_buffer()

    def close(self):
        self.ser.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def _sump_long(self, op: int, d0: int = 0, d1: int = 0, d2: int = 0, d3: int = 0):
        self.ser.write(bytes([op, d0 & 0xFF, d1 & 0xFF, d2 & 0xFF, d3 & 0xFF]))

    def reset(self):
        self.ser.write(b"\x00\x00\x00\x00\x00")
        time.sleep(0.02)
        self.ser.reset_input_buffer()

    def get_id(self) -> str:
        self.ser.write(b"\x02")
        return self.ser.read(4).decode("ascii", errors="replace")

    def get_metadata(self) -> dict:
        self.ser.write(b"\x04")
        meta = {}
        while True:
            tb = self.ser.read(1)
            if not tb:
                break
            tag = tb[0]
            if tag == 0x00:
                break
            if tag < 0x20:
                buf = bytearray()
                while True:
                    c = self.ser.read(1)
                    if not c or c == b"\x00":
                        break
                    buf += c
                val = buf.decode("utf-8", errors="replace")
                meta[{0x01: "name", 0x02: "fpga_ver", 0x03: "anc_ver"}.get(tag, f"str_{tag:#x}")] = val
            elif tag < 0x40:
                b4 = self.ser.read(4)
                if len(b4) < 4:
                    break
                val = struct.unpack(">I", b4)[0]
                meta[{0x20: "probes", 0x21: "sample_mem", 0x23: "max_rate_hz"}.get(tag, f"u32_{tag:#x}")] = val
            elif tag < 0x60:
                b1 = self.ser.read(1)
                if not b1:
                    break
                val = b1[0]
                meta[{0x40: "probes", 0x41: "protocol_ver"}.get(tag, f"u8_{tag:#x}")] = val
        return meta

    def ascii_cmd(self, ch: str) -> str:
        self.ser.reset_input_buffer()
        self.ser.write(ch.encode("ascii"))
        return self.ser.readline().decode("utf-8", errors="replace").strip()

    def capture(
        self,
        rate_hz: int = 1_000_000,
        samples: int = MAX_RAM_BYTES,
        rle: bool = False,
        trig_mask: int = 0,
        trig_val: int = 0,
        trig_rise: int = 0,
        trig_fall: int = 0,
        pre_pct: Optional[int] = None,
        selftest: bool = False,
    ) -> Tuple[List[int], float]:
        """Configure FPGA via SUMP, trigger capture, return chronological samples + actual rate."""
        self.reset()
        # Standard libsigrok OLS 100 MHz divider (mapped 5:1 to 20 MHz FPGA clock in firmware)
        clamped_rate = max(5_000, min(FPGA_BASE_CLK_HZ, rate_hz))
        div_100m = max(4, round(SUMP_BASE_CLK_HZ / clamped_rate) - 1)
        fpga_div = max(0, min(4095, ((div_100m + 1 + 2) // 5) - 1))
        actual_rate = FPGA_BASE_CLK_HZ / (fpga_div + 1)

        count = max(4, min(MAX_RAM_BYTES, ((samples + 3) // 4) * 4))
        has_trig = bool(trig_mask or trig_rise or trig_fall)
        if pre_pct is None:
            pre_pct = 10 if has_trig else 0
        pre_pct = max(0, min(95, pre_pct))
        post_samples = max(4, (((count * (100 - pre_pct)) // 100 + 3) // 4) * 4)
        rc_word = (count // 4) - 1
        dc_word = max(0, min(rc_word, (post_samples // 4) - 1))

        self._sump_long(0x80, div_100m & 0xFF, (div_100m >> 8) & 0xFF, (div_100m >> 16) & 0xFF, 0)
        self._sump_long(0x81, rc_word & 0xFF, (rc_word >> 8) & 0xFF, dc_word & 0xFF, (dc_word >> 8) & 0xFF)
        flags = 0x0038 | (0x0100 if rle else 0)
        self._sump_long(0x82, flags & 0xFF, (flags >> 8) & 0xFF, 0, 0)
        self._sump_long(0xC0, trig_mask, 0, 0, 0)
        self._sump_long(0xC1, trig_val, 0, 0, 0)
        self._sump_long(0xC2, 0, trig_rise, trig_fall, 0xEE)

        self.ser.write(b"\x03" if selftest else b"\x01")
        try:
            raw = self.ser.read(count)
        except KeyboardInterrupt:
            self.reset()
            raise
        if len(raw) != count:
            self.reset()
            raise RuntimeError(f"Capture timeout: got {len(raw)}/{count} bytes (FPGA cleanly aborted)")

        # SUMP returns newest-first; reverse to chronological (oldest-first)
        chrono = list(reversed(raw))
        if rle:
            chrono = expand_rle(chrono)
        return chrono, actual_rate


def expand_rle(tokens: List[int]) -> List[int]:
    """Expand native 7-bit SUMP RLE stream on the PC (libsigrok-compatible)."""
    out: List[int] = []
    has_val = False
    last = 0
    for b in tokens:
        if b & 0x80:
            if not has_val:
                continue  # Skip leading orphan count tokens after ring-buffer wrap
            cnt = b & 0x7F
            out.extend([last] * cnt)
        else:
            last = b & 0x7F
            has_val = True
            out.append(last)
    return out


# ---------------------------------------------------------------------------
# PC-Side Signal Metrology (Zero MCU / FPGA Compute)
# ---------------------------------------------------------------------------

def analyze_channels(samples: List[int], rate_hz: float) -> List[dict]:
    n = len(samples)
    results = []
    for ch in range(8):
        bits = [(s >> ch) & 1 for s in samples]
        highs = sum(bits)
        duty = (100.0 * highs / n) if n else 0.0
        rises = [i for i in range(1, n) if bits[i] == 1 and bits[i - 1] == 0]
        falls = [i for i in range(1, n) if bits[i] == 0 and bits[i - 1] == 1]
        freq = 0.0
        if len(rises) >= 2:
            span = rises[-1] - rises[0]
            avg_period = span / (len(rises) - 1)
            if avg_period > 0:
                freq = rate_hz / avg_period
            if span > 0:
                duty = 100.0 * sum(bits[rises[0]:rises[-1]]) / span
        elif len(rises) == 1 and len(falls) == 1:
            half = abs(falls[0] - rises[0])
            if half > 0:
                freq = rate_hz / (2.0 * half)
        results.append({
            "ch": ch,
            "duty": duty,
            "rises": len(rises),
            "falls": len(falls),
            "freq_hz": freq,
            "active": (highs > 0 and highs < n),
        })
    return results


def render_waveforms(samples: List[int], width: int = 80, channels: List[int] = None) -> str:
    if channels is None:
        channels = list(range(8))
    n = len(samples)
    if n == 0:
        return "(no samples)"
    step = max(1, n / width)
    lines = []
    for ch in channels:
        row = []
        for col in range(min(width, n)):
            idx = int(col * step)
            b = (samples[idx] >> ch) & 1
            row.append("▀" if b else "_")
        lines.append(f"CH{ch} |{''.join(row)}|")
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# PC-Side Protocol Decoders (UART / SPI / I2C — Zero MCU Overhead)
# ---------------------------------------------------------------------------

def decode_uart(samples: List[int], rate_hz: float, ch: int = 0, baud: int = 115200) -> List[int]:
    bits = [(s >> ch) & 1 for s in samples]
    spb = rate_hz / baud
    out = []
    i = 0
    # If capture starts mid-BREAK (initial LOW longer than 8.5 bit periods), skip to idle HIGH
    if bits and bits[0] == 0:
        first_hi = next((k for k, v in enumerate(bits) if v == 1), len(bits))
        if first_hi > int(spb * 8.5):
            i = first_hi
    while i < len(bits) - int(spb * 9.5):
        if (i == 0 and bits[0] == 0) or (i > 0 and bits[i - 1] == 1 and bits[i] == 0):  # Start bit
            stop_idx = int(round(i + 9.5 * spb))
            if stop_idx < len(bits) and bits[stop_idx] == 1:  # Valid stop bit (reject BREAK / low glitches)
                byte_val = 0
                for b in range(8):
                    idx = int(round(i + (b + 1.5) * spb))
                    if idx < len(bits) and bits[idx]:
                        byte_val |= (1 << b)
                out.append(byte_val)
                i = stop_idx
            else:
                i += 1
        else:
            i += 1
    return out


def decode_spi(samples: List[int], sck_ch: int = 0, mosi_ch: int = 1, miso_ch: int = 2, cs_ch: int = 3, mode: int = 0):
    cpol = (mode >> 1) & 1
    cpha = mode & 1
    sample_on_rising = (cpol == cpha)  # Mode 0 & 3 sample on rising edge; Mode 1 & 2 on falling edge
    mosi_bytes, miso_bytes = [], []
    m_cur = i_cur = bit = 0
    for idx in range(1, len(samples)):
        prev, cur = samples[idx - 1], samples[idx]
        if (cur >> cs_ch) & 1:
            bit = m_cur = i_cur = 0
            continue
        psck, csck = (prev >> sck_ch) & 1, (cur >> sck_ch) & 1
        edge = (not psck and csck) if sample_on_rising else (psck and not csck)
        if edge:
            m_cur = (m_cur << 1) | ((cur >> mosi_ch) & 1)
            i_cur = (i_cur << 1) | ((cur >> miso_ch) & 1)
            bit += 1
            if bit == 8:
                mosi_bytes.append(m_cur)
                miso_bytes.append(i_cur)
                bit = m_cur = i_cur = 0
    return mosi_bytes, miso_bytes


def decode_i2c(samples: List[int], scl_ch: int = 0, sda_ch: int = 1) -> List[str]:
    events = []
    byte_val = bit = 0
    in_frame = False
    for idx in range(1, len(samples)):
        p_scl, p_sda = (samples[idx - 1] >> scl_ch) & 1, (samples[idx - 1] >> sda_ch) & 1
        c_scl, c_sda = (samples[idx] >> scl_ch) & 1, (samples[idx] >> sda_ch) & 1
        if p_scl and c_scl and p_sda and not c_sda:
            events.append("START")
            in_frame = True
            byte_val = bit = 0
        elif p_scl and c_scl and not p_sda and c_sda:
            events.append("STOP")
            in_frame = False
        elif in_frame and not p_scl and c_scl:
            if bit < 8:
                byte_val = (byte_val << 1) | c_sda
                bit += 1
            else:
                ack = "ACK" if c_sda == 0 else "NACK"
                events.append(f"0x{byte_val:02X}({ack})")
                byte_val = bit = 0
    return events


# ---------------------------------------------------------------------------
# Exporters: Native sigrok (.sr), VCD (.vcd), CSV (.csv)
# ---------------------------------------------------------------------------

def export_sr(path: str, samples: List[int], rate_hz: float):
    """Write a native PulseView / sigrok .sr ZIP archive."""
    rate_int = int(round(rate_hz))
    if rate_int >= 1_000_000 and rate_int % 1_000_000 == 0:
        rate_str = f"{rate_int // 1_000_000} MHz"
    elif rate_int >= 1_000 and rate_int % 1_000 == 0:
        rate_str = f"{rate_int // 1_000} kHz"
    else:
        rate_str = f"{rate_int} Hz"

    metadata = (
        "[global]\n"
        "sigrok version=0.5.2\n\n"
        "[device 1]\n"
        "capturefile=logic-1\n"
        "total probes=8\n"
        f"samplerate={rate_str}\n"
        "unitsize=1\n"
        + "".join(f"probe{i + 1}=CH{i}\n" for i in range(8))
    )
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_STORED) as zf:
        zf.writestr("version", "2")
        zf.writestr("metadata", metadata)
        zf.writestr("logic-1-1", bytes(samples))


def export_vcd(path: str, samples: List[int], rate_hz: float):
    period_ns = max(1, int(round(1e9 / rate_hz)))
    syms = "!@#$%^&*"
    with open(path, "w") as f:
        f.write("$timescale 1ns $end\n$scope module shrike $end\n")
        for i in range(8):
            f.write(f"$var wire 1 {syms[i]} CH{i} $end\n")
        f.write("$upscope $end\n$enddefinitions $end\n")
        prev = None
        for t, s in enumerate(samples):
            if prev is None or s != prev:
                f.write(f"#{t * period_ns}\n")
                for i in range(8):
                    bit = (s >> i) & 1
                    if prev is None or ((prev >> i) & 1) != bit:
                        f.write(f"{bit}{syms[i]}\n")
                prev = s


def export_csv(path: str, samples: List[int], rate_hz: float):
    with open(path, "w") as f:
        f.write("sample,time_us,hex,CH0,CH1,CH2,CH3,CH4,CH5,CH6,CH7\n")
        for i, s in enumerate(samples):
            t_us = i * 1e6 / rate_hz
            bits = ",".join(str((s >> b) & 1) for b in range(8))
            f.write(f"{i},{t_us:.4f},0x{s:02X},{bits}\n")


def parse_rate(s: str) -> int:
    s = s.strip().upper()
    if s.endswith("M"):
        return int(float(s[:-1]) * 1_000_000)
    if s.endswith("K"):
        return int(float(s[:-1]) * 1_000)
    return int(float(s))


def main():
    p = argparse.ArgumentParser(description="Shrike-Fi Logic Analyzer PC-Side Swiss-Army CLI")
    p.add_argument("-p", "--port", default="/dev/ttyACM0", help="Serial port (default: /dev/ttyACM0)")
    p.add_argument("-b", "--baud", type=int, default=115200, help="Baud rate (default: 115200)")
    sub = p.add_subparsers(dest="cmd", required=True)

    sub.add_parser("info", help="Query SUMP ID, metadata, FPGA status, Qwiic I2C, and ADC1")
    sub.add_parser("selftest", help="Run 20 MHz FPGA counter self-test")
    sub.add_parser("i2c", help="Run 9-clock bus-unstick + Qwiic I2C scan (GPIO6/7)")

    p_v = sub.add_parser("volt", help="Read DC voltage on header GPIO1 (ADC1_CH0)")
    p_v.add_argument("--watch", action="store_true", help="Continuously poll every 0.5s")

    p_g = sub.add_parser("gen", help="Cycle or set GPIO0 hardware signal generator")
    p_g.add_argument("mode", nargs="?", choices=["cycle", "off", "10k", "100k", "1m"], default="cycle")

    p_c = sub.add_parser("capture", help="Capture waveforms, compute PC metrics, decode & export")
    p_c.add_argument("-r", "--rate", default="1M", help="Sample rate (e.g. 20M, 1M, 100K)")
    p_c.add_argument("-n", "--samples", type=int, default=MAX_RAM_BYTES, help="Raw bytes (4..256)")
    p_c.add_argument("--rle", action="store_true", help="Enable 7-ch hardware RLE compression")
    p_c.add_argument("--pre", type=int, default=None, help="Pre-trigger buffer %% (0..95; default 10 when triggered)")
    p_c.add_argument("--trig-mask", type=lambda x: int(x, 0), default=0)
    p_c.add_argument("--trig-val", type=lambda x: int(x, 0), default=0)
    p_c.add_argument("--trig-rise", type=lambda x: int(x, 0), default=0)
    p_c.add_argument("--trig-fall", type=lambda x: int(x, 0), default=0)
    p_c.add_argument("--selftest", action="store_true", help="Capture FPGA internal test counter")
    p_c.add_argument("--decode", choices=["uart", "spi", "i2c"], help="Run PC protocol decoder")
    p_c.add_argument("--uart-ch", type=int, default=0, help="UART RX/TX channel (default: 0)")
    p_c.add_argument("--uart-baud", type=int, default=115200)
    p_c.add_argument("--spi-pins", default="0,1,2,3", help="SPI channels SCK,MOSI,MISO,CS (default: 0,1,2,3)")
    p_c.add_argument("--spi-mode", type=int, choices=[0, 1, 2, 3], default=0, help="SPI CPOL/CPHA mode (default: 0)")
    p_c.add_argument("--i2c-pins", default="0,1", help="I2C channels SCL,SDA (default: 0,1)")
    p_c.add_argument("--sigrok", help="Pipe capture directly into sigrok-cli -P <spec> (any of 100+ decoders, e.g. 'rgb_led_ws281x:din=CH0')")
    p_c.add_argument("--sigrok-ann", help="Optional sigrok-cli -A <annotation> filter")
    p_c.add_argument("-o", "--out", help="Export file (.sr, .vcd, or .csv)")

    args = p.parse_args()

    with ShrikeDevice(args.port, args.baud) as dev:
        if args.cmd == "info":
            dev.reset()
            print("SUMP ID:   ", dev.get_id())
            print("Metadata:  ", dev.get_metadata())
            print("Status:    ", dev.ascii_cmd("S"))
            print("Qwiic I2C: ", dev.ascii_cmd("I"))
            print("ADC1:      ", dev.ascii_cmd("V"))

        elif args.cmd == "selftest":
            samples, rate = dev.capture(rate_hz=FPGA_BASE_CLK_HZ, samples=256, selftest=True)
            diffs = [(samples[i + 1] - samples[i]) & 0xFF for i in range(len(samples) - 1)]
            ok = sum(1 for d in diffs if d == 1)
            print(f"20 MHz Self-Test: {len(samples)} bytes @ {rate/1e6:.2f} MHz | {ok}/{len(diffs)} consecutive steps == 1")
            if ok != len(diffs):
                sys.exit(1)
            print("PASS")

        elif args.cmd == "i2c":
            print(dev.ascii_cmd("I"))

        elif args.cmd == "volt":
            try:
                while True:
                    print(dev.ascii_cmd("V"))
                    if not args.watch:
                        break
                    time.sleep(0.5)
            except KeyboardInterrupt:
                pass

        elif args.cmd == "gen":
            target = {"off": "OFF", "10k": "10 kHz", "100k": "100 kHz", "1m": "1 MHz"}.get(args.mode)
            if not target:
                print(dev.ascii_cmd("G"))
            else:
                for _ in range(5):
                    resp = dev.ascii_cmd("G")
                    if target in resp:
                        print(resp)
                        break

        elif args.cmd == "capture":
            rate_hz = parse_rate(args.rate)
            samples, actual_rate = dev.capture(
                rate_hz=rate_hz,
                samples=args.samples,
                rle=args.rle,
                trig_mask=args.trig_mask,
                trig_val=args.trig_val,
                trig_rise=args.trig_rise,
                trig_fall=args.trig_fall,
                pre_pct=args.pre,
                selftest=args.selftest,
            )
            print(f"Captured {len(samples)} samples @ {actual_rate/1e6:.4f} MHz (RLE={args.rle})")
            print(render_waveforms(samples))
            print("\nChannel Metrics (computed on PC):")
            for m in analyze_channels(samples, actual_rate):
                if m["active"]:
                    print(f"  CH{m['ch']}: freq={m['freq_hz']:.1f} Hz | duty={m['duty']:.1f}% | rises={m['rises']} falls={m['falls']}")
            if args.decode == "uart":
                data = decode_uart(samples, actual_rate, ch=args.uart_ch, baud=args.uart_baud)
                print(f"\nUART (CH{args.uart_ch} @ {args.uart_baud}): {bytes(data)!r}")
            elif args.decode == "spi":
                sck, mosi_ch, miso_ch, cs_ch = [int(x) for x in args.spi_pins.split(",")]
                mosi, miso = decode_spi(samples, sck_ch=sck, mosi_ch=mosi_ch, miso_ch=miso_ch, cs_ch=cs_ch, mode=args.spi_mode)
                print(f"\nSPI Mode {args.spi_mode} (SCK={sck} MOSI={mosi_ch} MISO={miso_ch} CS={cs_ch}): MOSI={bytes(mosi).hex(' ')} MISO={bytes(miso).hex(' ')}")
            elif args.decode == "i2c":
                scl, sda = [int(x) for x in args.i2c_pins.split(",")]
                ev = decode_i2c(samples, scl_ch=scl, sda_ch=sda)
                print(f"\nI2C (SCL={scl} SDA={sda}): {' '.join(ev)}")
            if args.sigrok:
                sr_script = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "scripts", "run_sigrok.sh")
                sr_bin = sr_script if os.path.exists(sr_script) else "sigrok-cli"
                with tempfile.NamedTemporaryFile(suffix=".sr", delete=False) as tf:
                    tmp_sr = tf.name
                try:
                    export_sr(tmp_sr, samples, actual_rate)
                    cmd = [sr_bin, "-i", tmp_sr, "-P", args.sigrok]
                    if args.sigrok_ann:
                        cmd += ["-A", args.sigrok_ann]
                    r = subprocess.run(cmd, capture_output=True, text=True)
                    print(f"\nsigrok-cli ({args.sigrok}):")
                    if r.stdout.strip():
                        print(r.stdout.strip())
                    elif r.stderr.strip():
                        print(r.stderr.strip())
                    else:
                        print("(no decoded events)")
                finally:
                    if os.path.exists(tmp_sr):
                        os.remove(tmp_sr)
            if args.out:
                if args.out.endswith(".sr"):
                    export_sr(args.out, samples, actual_rate)
                elif args.out.endswith(".vcd"):
                    export_vcd(args.out, samples, actual_rate)
                else:
                    export_csv(args.out, samples, actual_rate)
                print(f"\nExported -> {args.out}")


if __name__ == "__main__":
    main()
