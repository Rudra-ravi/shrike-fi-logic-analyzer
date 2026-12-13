#!/usr/bin/env python3
"""Live hardware verification for Shrike-Fi Sigrok Logic Analyzer v2.0."""
import sys
import time
import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyACM0"
BAUD = int(sys.argv[2]) if len(sys.argv) > 2 else 115200

def main():
    print(f"Opening {PORT} @ {BAUD}...")
    ser = serial.Serial(PORT, BAUD, timeout=2.0)

    # Reset ESP32-S3 via RTS and capture boot log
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
            if b"v2.0 ready" in boot_buf:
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

    # 1. SUMP Reset (5x 0x00) + ID (0x02)
    ser.write(b"\x00\x00\x00\x00\x00\x02")
    resp = ser.read(4)
    print(f"[1] SUMP ID: {resp!r}")
    assert resp == b"1ALS", f"Expected b'1ALS', got {resp!r}"

    # 2. SUMP Metadata (0x04)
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
    assert b"2.0" in meta

    # 3. Full 128-byte FPGA Self-Test Capture @ 25 MHz
    # div=0 (25 MHz), read=128 ((31+1)*4 -> 0x1F), delay=127
    ser.write(b"\x80\x00\x00\x00\x00")
    ser.write(b"\x81\x1f\x00\x1f\x00")
    ser.write(b"\x82\x38\x00\x00\x00")  # raw 8-bit mode
    ser.write(b"\xc0\x00\x00\x00\x00")
    ser.write(b"\xc1\x00\x00\x00\x00")
    ser.write(b"\x03")                  # SELFTEST
    samples = ser.read(128)
    print(f"[3] 128-byte @ 25MHz FPGA Capture ({len(samples)} bytes): {samples[:12].hex(' ')} ...")
    assert len(samples) == 128, f"Expected 128 samples, got {len(samples)}"
    diffs = [(samples[i] - samples[i + 1]) & 0xFF for i in range(len(samples) - 1)]
    ok_steps = sum(1 for d in diffs if d == 1)
    print(f"[3] Counter step check: {ok_steps}/{len(diffs)} consecutive steps == 1")
    assert ok_steps == len(diffs), f"Unexpected diffs: {diffs[:16]}"

    # 4. Swiss-Army-Knife CLI checks ('S', 'G', 'F')
    ser.reset_input_buffer()
    ser.write(b"S")
    line_s = ser.readline().decode(errors="replace").strip()
    print(f"[4] CLI 'S': {line_s}")
    assert "Shrike-Fi LA v2.0" in line_s

    ser.write(b"G")
    line_g = ser.readline().decode(errors="replace").strip()
    print(f"[5] CLI 'G': {line_g}")
    assert "GEN=10 kHz" in line_g

    ser.write(b"F")
    line_f = ser.readline().decode(errors="replace").strip()
    print(f"[6] CLI 'F': {line_f}")
    assert line_f.startswith("FREQ=")

    # Turn generator back off
    ser.write(b"GGG")
    time.sleep(0.1)
    ser.reset_input_buffer()

    print("=== ALL LIVE v2.0 HARDWARE TESTS PASSED 100% ===")
    ser.close()

if __name__ == "__main__":
    main()
