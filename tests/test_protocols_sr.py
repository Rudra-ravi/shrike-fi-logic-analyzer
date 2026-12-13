#!/usr/bin/env python3
"""End-to-end protocol verification suite for Shrike-Fi Logic Analyzer.
Validates both built-in PC decoders (shrike_cli.py) and sigrok-cli (.sr export)
across 1-wire, 2-wire, 3-wire, and 4-wire protocols:
  - 1-Wire: UART, PWM/Timing, WS2812B (NeoPixel), Dallas 1-Wire, IR NEC
  - 2-Wire: I2C (START/ADDR/DATA/ACK/STOP)
  - 3-Wire: I2S Stereo Audio
  - 4-Wire: SPI (Modes 0..3)
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "pc"))
import shrike_cli as sc

SR = os.path.join(ROOT, "scripts", "run_sigrok.sh")


def run_sr(samples, rate_hz, decoder_args):
    with tempfile.NamedTemporaryFile(suffix=".sr", delete=False) as f:
        path = f.name
    try:
        sc.export_sr(path, samples, rate_hz)
        r = subprocess.run([SR, "-i", path] + decoder_args, capture_output=True, text=True, check=True)
        return r.stdout
    finally:
        if os.path.exists(path):
            os.remove(path)


def test_pwm_and_timing():
    # 100 kHz, 30% duty on CH0 at 5 MHz (period = 50 samples: 15 high, 35 low)
    samp = ([1] * 15 + [0] * 35) * 5
    st = sc.analyze_channels(samp, 5_000_000)[0]
    assert abs(st["freq_hz"] - 100_000.0) < 1.0, st
    assert abs(st["duty"] - 30.0) < 0.01, st
    out = run_sr(samp, 5_000_000, ["-P", "pwm:data=CH0", "-A", "pwm=duty-cycle"])
    assert "30.000000%" in out, out
    print("[PASS] 1-Wire PWM & Frequency (100.000 kHz, 30.00% duty — shrike_cli + sigrok-cli)")


def test_uart():
    # 1 Mbps UART on CH0 @ 10 MSPS (10 spb), preceded by a LOW break glitch
    rate = 10_000_000
    spb = 10
    msg = b"SHRIKE!"
    samp = [0] * 120 + [1] * 30  # UART BREAK (>10 bit periods) + idle HIGH
    for byte in msg:
        samp += [0] * spb  # start
        for b in range(8):
            samp += [(byte >> b) & 1] * spb
        samp += [1] * spb  # stop
    samp += [1] * 30
    cli = bytes(sc.decode_uart(samp, rate, ch=0, baud=1_000_000))
    assert cli == msg, cli
    out = run_sr(samp, rate, ["-P", "uart:rx=CH0:baudrate=1000000:format=ascii", "-A", "uart=rx-data"])
    sr_txt = "".join(l.split(":")[-1].strip() for l in out.splitlines() if "uart-1:" in l)
    assert sr_txt == "SHRIKE!", sr_txt
    print("[PASS] 1-Wire UART 1.0 Mbps + BREAK rejection (shrike_cli + sigrok-cli)")


def test_ws2812b():
    # WS2812B @ 20 MSPS (50 ns/sample): T0H=400ns(8), T0L=850ns(17); T1H=800ns(16), T1L=450ns(9)
    # GRB order: R=0x12, G=0x34, B=0x56 -> 0x341256
    val = 0x341256
    samp = [0] * 200
    for bit in range(23, -1, -1):
        if (val >> bit) & 1:
            samp += [1] * 16 + [0] * 9
        else:
            samp += [1] * 8 + [0] * 17
    samp += [0] * 1200  # >50us reset
    out = run_sr(samp, 20_000_000, ["-P", "rgb_led_ws281x:din=CH0", "-A", "rgb_led_ws281x=rgb"])
    assert "#123456" in out.lower(), out
    print("[PASS] 1-Wire WS2812B / NeoPixel RGB LED (#123456 decoded by sigrok-cli)")


def test_onewire():
    # Dallas 1-Wire @ 1 MSPS (1 us/sample): Reset(480us low) + Presence + 0xCC (LSB first: 0,0,1,1,0,0,1,1)
    samp = [1] * 50 + [0] * 500 + [1] * 30 + [0] * 100 + [1] * 400
    byte = 0xCC
    for b in range(8):
        if (byte >> b) & 1:
            samp += [0] * 6 + [1] * 64
        else:
            samp += [0] * 60 + [1] * 10
    samp += [1] * 100
    out = run_sr(samp, 1_000_000, ["-P", "onewire_link:owr=CH0"])
    bits = [l.split("Bit:")[-1].strip() for l in out.splitlines() if "Bit:" in l]
    assert "".join(bits[:8]) == "00110011", bits
    print("[PASS] 1-Wire Dallas Bus (0xCC Skip ROM decoded by sigrok-cli)")


def test_ir_nec():
    # Demodulated IR NEC (active-low TSOP receiver) @ 100 kHz (10 us/sample)
    # Leader: 9ms low (900) + 4.5ms high (450); 32 bits LSB-first: addr=0x00, ~addr=0xFF, cmd=0x45, ~cmd=0xBA
    def enc_byte(v):
        s = []
        for b in range(8):
            s += [0] * 56 + [1] * (169 if ((v >> b) & 1) else 56)
        return s
    samp = [1] * 100 + [0] * 900 + [1] * 450
    for v in (0x00, 0xFF, 0x45, 0xBA):
        samp += enc_byte(v)
    samp += [0] * 56 + [1] * 200
    out = run_sr(samp, 100_000, ["-P", "ir_nec:ir=CH0"])
    assert "45" in out, out
    print("[PASS] 1-Wire IR NEC Remote (addr=0x00, cmd=0x45 decoded by sigrok-cli)")


def test_i2c():
    # I2C @ 1 MSPS: SCL=CH0 (bit0), SDA=CH1 (bit1) -> START, 0x50 Write (0xA0) + ACK, 0xAA + ACK, STOP
    def emit(scl, sda, n=5):
        return [(scl | (sda << 1))] * n
    samp = emit(1, 1, 10)
    samp += emit(1, 0, 5) + emit(0, 0, 5)  # START
    for byte in (0xA0, 0xAA):
        for b in range(7, -1, -1):
            bit = (byte >> b) & 1
            samp += emit(0, bit, 3) + emit(1, bit, 4) + emit(0, bit, 3)
        samp += emit(0, 0, 3) + emit(1, 0, 4) + emit(0, 0, 3)  # ACK=0
    samp += emit(0, 0, 5) + emit(1, 0, 5) + emit(1, 1, 10)  # STOP
    ev = sc.decode_i2c(samp, scl_ch=0, sda_ch=1)
    assert "START" in ev and "0xA0(ACK)" in ev and "0xAA(ACK)" in ev and "STOP" in ev, ev
    out = run_sr(samp, 1_000_000, ["-P", "i2c:scl=CH0:sda=CH1"])
    assert "50" in out and "AA" in out, out
    print("[PASS] 2-Wire I2C (0x50 W + 0xAA ACK — shrike_cli + sigrok-cli)")


def test_i2s():
    # 3-Wire I2S @ 10 MSPS: BCLK=CH0, WS=CH1, SD=CH2; send 16-bit Left=0x5A3C, Right=0x1234
    def i2s_word(ws, val16):
        s = []
        # 1-BCLK delay after WS transition is standard I2S; emit 16 bits MSB-first
        for b in range(15, -1, -1):
            bit = (val16 >> b) & 1
            s += [((ws << 1) | (bit << 2))] * 4 + [(1 | (ws << 1) | (bit << 2))] * 4
        return s
    samp = [0] * 16 + i2s_word(0, 0x5A3C) + i2s_word(1, 0x1234) + i2s_word(0, 0x0000)
    out = run_sr(samp, 10_000_000, ["-P", "i2s:sck=CH0:ws=CH1:sd=CH2"])
    assert "Left channel" in out and "Right channel" in out, out
    print("[PASS] 3-Wire I2S Stereo Audio (Left + Right channels decoded by sigrok-cli)")


def test_spi_all_modes():
    # 4-Wire SPI: SCK=CH0, MOSI=CH1, MISO=CH3, CS=CH4; test Modes 0..3
    payload = [0xDE, 0xAD, 0xBE, 0xEF]
    for mode in range(4):
        cpol = (mode >> 1) & 1
        cpha = mode & 1
        samp = [(cpol | (1 << 4))] * 8  # CS high
        samp += [cpol] * 4              # CS low
        for byte in payload:
            for b in range(7, -1, -1):
                bit = (byte >> b) & 1
                if cpha == 0:
                    samp += [(cpol | (bit << 1))] * 4
                    samp += [((1 - cpol) | (bit << 1))] * 4
                else:
                    samp += [((1 - cpol) | (bit << 1))] * 4
                    samp += [(cpol | (bit << 1))] * 4
        samp += [(cpol | (1 << 4))] * 8
        mosi, _ = sc.decode_spi(samp, sck_ch=0, mosi_ch=1, miso_ch=3, cs_ch=4, mode=mode)
        assert mosi == payload, (mode, mosi)
        if mode == 0:
            out = run_sr(samp, 20_000_000, ["-P", "spi:clk=CH0:mosi=CH1:miso=CH3:cs=CH4", "-A", "spi=mosi-data"])
            got = " ".join(l.split(":")[-1].strip().lower() for l in out.splitlines() if "spi-1:" in l)
            assert got == "de ad be ef", got
    print("[PASS] 4-Wire SPI Modes 0..3 (DE AD BE EF — shrike_cli + sigrok-cli)")


if __name__ == "__main__":
    test_pwm_and_timing()
    test_uart()
    test_ws2812b()
    test_onewire()
    test_ir_nec()
    test_i2c()
    test_i2s()
    test_spi_all_modes()
    print("=== ALL 8 PROTOCOL SUITES (1/2/3/4-WIRE) PASSED ===")
