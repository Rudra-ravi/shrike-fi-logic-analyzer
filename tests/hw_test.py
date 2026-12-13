#!/usr/bin/env python3
"""Live hardware verification for Shrike-Fi Sigrok Logic Analyzer v2.1."""
import sys
import time
import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyACM0"
BAUD = int(sys.argv[2]) if len(sys.argv) > 2 else 115200

def main():
    print(f"Opening {PORT} @ {BAUD}...")
    ser = serial.Serial(PORT, BAUD, timeout=2.5)

    ser.dtr = False
    ser.rts = True
    time.sleep(0.1)
    ser.rts = False

    print("--- Boot Log ---")
    t0 = time.time()
    boot_buf = b""
    while time.time() - t0 < 2.5:
        chunk = ser.read(ser.in_waiting or 1)
        if chunk:
            boot_buf += chunk
            if b"v2.3 ready" in boot_buf:
                time.sleep(0.15)
                boot_buf += ser.read(ser.in_waiting)
                break
    for line in boot_buf.decode("utf-8", errors="replace").splitlines():
        if "fpga_bridge" in line or "shrike_la" in line:
            print(line)
    print("--- End Boot Log ---")
    assert b"FPGA responding! status=0xA0" in boot_buf, "FPGA did not respond with 0xA0!"
    assert b"ram[0..7]=00 01 02 03 04 05 06 07" in boot_buf, "Boot RAM self-test mismatch!"

    ser.reset_input_buffer()

    # 1. SUMP Reset + ID
    ser.write(b"\x00\x00\x00\x00\x00\x02")
    resp = ser.read(4)
    print(f"[1] SUMP ID: {resp!r}")
    assert resp == b"1ALS"

    # 2. SUMP Metadata
    ser.write(b"\x04")
    meta = b""
    while True:
        b = ser.read(1)
        if not b:
            break
        meta += b
        if meta.endswith(b"\x41\x02\x00"):
            break
    print(f"[2] SUMP Metadata ({len(meta)} bytes): {meta!r}")
    assert b"Shrike-Fi Logic Analyzer" in meta
    assert b"2.3" in meta

    # 3. Full 256-byte FPGA Self-Test Capture @ 20 MHz (libsigrok 100MHz div=4 -> 20MHz)
    ser.write(b"\x80\x04\x00\x00\x00")
    ser.write(b"\x81\x3f\x00\x3f\x00")  # (63+1)*4 = 256 bytes
    ser.write(b"\x82\x38\x00\x00\x00")
    ser.write(b"\xc0\x00\x00\x00\x00")
    ser.write(b"\xc1\x00\x00\x00\x00")
    ser.write(b"\x03")                  # SELFTEST
    samples = ser.read(256)
    print(f"[3] 256-byte @ 25MHz FPGA Capture ({len(samples)} bytes): {samples[:12].hex(' ')} ...")
    assert len(samples) == 256
    diffs = [(samples[i] - samples[i + 1]) & 0xFF for i in range(len(samples) - 1)]
    ok_steps = sum(1 for d in diffs if d == 1)
    print(f"[3] Counter step check: {ok_steps}/{len(diffs)} consecutive steps == 1")
    assert ok_steps == len(diffs), f"Unexpected diffs: {diffs[:16]}"

    # 4. Swiss-Army-Knife CLI checks ('S', 'G', 'F', 'I', 'V')
    ser.reset_input_buffer()
    ser.write(b"S")
    line_s = ser.readline().decode(errors="replace").strip()
    print(f"[4] CLI 'S': {line_s}")
    assert "Shrike-Fi LA v2.3" in line_s and "RAM=256B+RLE" in line_s

    # Cycle generator to 10 kHz, verify F preserves it, cycle to OFF
    ser.write(b"G")
    line_g1 = ser.readline().decode(errors="replace").strip()
    print(f"[5] CLI 'G': {line_g1}")
    assert "GEN=10 kHz" in line_g1

    ser.write(b"F")
    line_f = ser.readline().decode(errors="replace").strip()
    print(f"[6] CLI 'F': {line_f}")
    assert line_f.startswith("FREQ=")

    # Cycle through 100k -> 1M -> OFF
    for _ in range(3):
        ser.write(b"G")
        line_g = ser.readline().decode(errors="replace").strip()
    print(f"[7] CLI 'G' (OFF): {line_g}")
    assert "OFF" in line_g

    # Qwiic I2C scan ('I')
    ser.write(b"I")
    line_i = ser.readline().decode(errors="replace").strip()
    print(f"[8] CLI 'I': {line_i}")
    assert line_i.startswith("I2C(Qwiic GPIO6/7):")

    # ADC1 Voltmeter ('V')
    ser.write(b"V")
    line_v = ser.readline().decode(errors="replace").strip()
    print(f"[9] CLI 'V': {line_v}")
    assert line_v.startswith("ADC(GPIO1)=") and line_v.endswith("mV")

    print("=== ALL LIVE v2.1 HARDWARE TESTS PASSED 100% ===")
    ser.close()

if __name__ == "__main__":
    main()
