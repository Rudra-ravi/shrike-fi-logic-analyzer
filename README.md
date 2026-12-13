# Shrike-Fi Logic Analyzer (`sigrok` / PulseView)

**The first 100% open-source, CLI-built FPGA + ESP32-S3 Logic Analyzer & Swiss-Army-Knife Lab Tool for the [Vicharak Shrike-Fi](https://github.com/vicharak-in/shrike).**

Built with **zero proprietary vendor IDEs** — pure Verilog synthesized and packed to a 46,408-byte **Renesas ForgeFPGA (`SLG47910V`)** bitstream using [`Project-Inkwell/forgefpga-flow`](https://github.com/Project-Inkwell/forgefpga-flow) (`yowasp-yosys` + `nextpnr-himbaechel`), embedded directly into an **ESP-IDF** firmware image for the onboard **ESP32-S3FN8**, and speaking the standard **SUMP (`ols`)** protocol natively to **sigrok-cli** and **PulseView**.

---

## Features

- **20.000 MHz Crystal-Locked Hardware Sampling (Strict Worst-Case Timing Closure)**: Driven by the onboard 50 MHz crystal oscillator (`X1` on `GPIO2`, `REF_CLK_SEL=1`) via `SLG_PLL` (`FBDIV=24, REFDIV=2, POSTDIV1=6, POSTDIV2=5`), exact 100 MHz / 5 SUMP ratio (`+0.000%` measured frequency error across `10 kHz–500 kHz`), 2-FF synchronized probes with weak `-pullup 1x` anti-crosstalk inputs (`22.88–24.33 MHz` RCworst / `42.96–45.41 MHz` Typical — zero `--timing-allow-fail`).
- **Native SUMP (`ols`) v2 Protocol**: Plug-and-play with **PulseView** and **sigrok-cli** (100 MHz SUMP divider compliant) over either USB-C port (Native USB-Serial/JTAG `/dev/ttyACM*` at **`330 cap/s` / `3.0 ms` p50** or CH9102X UART0 `/dev/ttyUSB*` at `115200`).
- **Lossless Real-Time Hardware RLE Compression**: 7-channel native SUMP Run-Length Encoding in FPGA fabric (`256×8` single-port `RAM128X1S` = up to **32,000+ cycles** of SPI/I2C/UART burst capture; verified bit-perfect live UART decode up to **2.00 Mbps**).
- **Level + Rising/Falling-Edge Hardware Trigger Engine**: Full-speed 20 MHz trigger matching (`mask/val`, `trig_rise`, `trig_fall`) with `pll_lock` gating and clean `prev_samp` initialization.
- **Built-In Signal Generator (`GPIO0`)**: Programmable hardware square-wave generator (`OFF` / `10 kHz` / `100 kHz` / `1 MHz`) for instant loopback testing or DUT stimulation.
- **Zero-LUT ESP32-S3 Swiss-Army Lab Tools**: Coexists seamlessly with binary SUMP — send `S` (status), `F` (CH0 frequency in Hz), `G` (cycle signal generator), `I` (Qwiic `GPIO6/7` I2C bus scanner + 9-clock unstick), `V` (`GPIO1` eFuse-calibrated `adc_cali` DC voltmeter in mV), or `?` (help).
- **Auto-Configured FPGA on Boot**: The 46,408-byte `bitstream_spi.bin` is embedded inside the ESP32-S3 firmware (`EMBED_FILES`) and streamed automatically over SPI2 on power-up with a hardware self-test.

---

## Architecture

```mermaid
flowchart LR
    P["PMOD J6 Probes\n(GPIO8..GPIO15, 3.3V)"] --> FPGA
    GEN["Signal Gen Output\n(GPIO0)"] <-- FPGA
    subgraph FPGA["Renesas ForgeFPGA SLG47910V (20.000 MHz Crystal SLG_PLL)"]
        SYNC["2-FF Sync\n(-pullup 1x)"] --> DIV["Clock Divider\n(20 MHz / (div+1))"]
        DIV --> TRIG["Level + Edge\nTrigger Engine"]
        TRIG --> RLE["Raw / RLE\nEncoder"]
        RLE --> RAM["256x8 LUTRAM\nRing Buffer"]
        RAM --> SPIS["SPI Slave\n(Mode 0)"]
    end
    SPIS <-->|"SPI2 (GPIO10-13) + EN/PWR (GPIO9/8)"| MCU
    subgraph MCU["ESP32-S3FN8 (ESP-IDF)"]
        LOAD["Boot Bitstream\nLoader (46 KB)"]
        SUMP["SUMP (ols) v2 +\nSwiss-Army CLI"]
    end
    SUMP <-->|"USB-C (Native USB or CH9102X)"| PC["sigrok-cli / PulseView"]
```

---

## Hardware Pinout (Shrike-Fi v1_r0.3)

Verified directly from [docs/shrike-fi_schematics.pdf](docs/shrike-fi_schematics.pdf):

### Logic Analyzer Probes — PMOD Connector `J6` (3.3 V Logic Max!)

| Channel | PMOD J6 Pin | FPGA Pin | Notes |
| :---: | :---: | :---: | :--- |
| **CH0** | Pin 6 | `GPIO8` | Also used by `F` frequency estimator |
| **CH1** | Pin 5 | `GPIO9` | |
| **CH2** | Pin 8 | `GPIO10` | |
| **CH3** | Pin 7 | `GPIO11` | |
| **CH4** | Pin 10 | `GPIO12` | |
| **CH5** | Pin 9 | `GPIO13` | |
| **CH6** | Pin 12 | `GPIO14` | |
| **CH7** | Pin 11 | `GPIO15` | |
| **GND** | Pins 3, 4 | `GND` | Connect to DUT ground |
| **3.3 V** | Pins 1, 2 | `VDD_3V3` | Power rail (output) |

### Side-Header Profile (`PINOUT=side`, if PMOD `J6` is Not Soldered)

Build and flash with `make flash PINOUT=side PORT=/dev/ttyACM0` ([shrike_fi_side.pcf](fpga/pins/shrike_fi_side.pcf)) to map all 5 FPGA pins on side header `J5` directly to `CH0–CH4`:

| Channel | Side Header `J5` Silkscreen | FPGA Pin |
| :---: | :---: | :---: |
| **`CH0`** | **`F_IO17`** | `GPIO17` |
| **`CH1`** | **`F_IO18`** | `GPIO18` |
| **`CH2`** | **`F_IO0`** | `GPIO0` |
| **`CH3`** | **`F_IO1`** | `GPIO1` |
| **`CH4`** | **`F_IO7`** | `GPIO7` |

### Auxiliary & Internal Pins

| Function | Pin | Notes |
| :--- | :--- | :--- |
| **Signal Generator Out** | FPGA `GPIO0` (Header J5 Pin 16) | Wire to `CH0` (`GPIO8`) for instant loopback test |
| **FPGA Status LED** | FPGA `GPIO16` (Blue LED D12) | Lit while armed / capturing |
| **MCU Activity LED** | ESP32-S3 `GPIO21` (Blue LED D13) | Lit during capture & readout |
| **Internal SPI2 Bridge** | ESP32 `GPIO8–13` ↔ FPGA `PWR/EN/GPIO3–6` | Onboard (no external wiring needed) |

> **Warning:** SLG47910V I/Os are **3.3 V max**. Do not connect 5 V signals without a level shifter or series resistor divider.

---

## Quick Start (100% CLI)

### Prerequisites
- Linux with `git`, `cmake`, `ninja`, `g++`, `python3`, `iverilog`, `vvp`
- [ESP-IDF v5.x / v6.x](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/get-started/) (`IDF_PATH` exported or passed to `make`)

### 1. Install the Open-Source FPGA Toolchain
```bash
./scripts/setup_toolchain.sh
```
This clones `Project-Inkwell/forgefpga-flow`, installs `yowasp-yosys 0.71` in `tools/.venv`, and builds `nextpnr-himbaechel` for `slg47910`.

### 2. Simulate, Synthesize, Test & Build Everything
```bash
make all
```
Or run individual targets:
```bash
make fpga-sim     # Icarus Verilog testbench (raw, edge+RLE, signal generator)
make fpga         # Synthesize & P&R -> fpga/build/bitstream_spi.bin (46,408 bytes)
make test-sump    # Host C unit tests for SUMP protocol
make firmware     # Build ESP32-S3 firmware with embedded FPGA bitstream
```

### 3. Flash & Verify Live Hardware
```bash
make flash PORT=/dev/ttyACM0

# Run automated live hardware verification (boot, SUMP ID/metadata, 25 MHz capture, CLI)
python3 tests/hw_test.py /dev/ttyACM0 115200
```

---

## Using with `sigrok-cli` & PulseView

### PulseView
1. Plug in your Shrike-Fi via USB-C.
2. Click **Connect to Device**.
3. Driver: **OpenBench Logic Sniffer & SUMP compatibles (`ols`)**.
4. Interface: **Serial Port** → `/dev/ttyACM0` (or `/dev/ttyUSB0`) at `115200` baud.
5. Click **Scan for devices** → select **Shrike-Fi Logic Analyzer**.

### `sigrok-cli`
Use system `sigrok-cli` or the bundled wrapper [scripts/run_sigrok.sh](scripts/run_sigrok.sh):
```bash
# Scan
./scripts/run_sigrok.sh -d ols:conn=/dev/ttyACM0:serialcomm=115200/8n1 --scan

# Capture 256 samples at 20 MHz
./scripts/run_sigrok.sh -d ols:conn=/dev/ttyACM0:serialcomm=115200/8n1 \
  --config samplerate=20MHz --samples 256 -o capture.sr

# Capture with hardware RLE compression enabled
./scripts/run_sigrok.sh -d ols:conn=/dev/ttyACM0:serialcomm=115200/8n1 \
  --config samplerate=20MHz:rle=on --samples 256 -o rle.sr
```

### Lightweight PC-Side Swiss-Army CLI (`pc/shrike_cli.py`)
All heavy compute (RLE expansion, full-period frequency/duty-cycle metrology, UART/SPI/I2C decoding, direct `--sigrok` bridge to 100+ `libsigrokdecode` decoders, terminal waveform rendering, and `.sr`/`.vcd`/`.csv` export) runs on the PC so the Shrike-Fi firmware stays ultra-thin. See **[docs/PROTOCOLS.md](docs/PROTOCOLS.md)** for the full 1-wire / 2-wire / 3-wire / 4-wire protocol cookbook.

```bash
# Board info, FPGA status, Qwiic I2C scan & ADC1 voltage
python3 pc/shrike_cli.py -p /dev/ttyACM0 info

# 20 MHz hardware self-test
python3 pc/shrike_cli.py -p /dev/ttyACM0 selftest

# Capture waveforms, render in terminal, print per-channel freq/duty, export to PulseView (.sr) / GTKWave (.vcd)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 20M --rle -o capture.sr

# Built-in PC decoders (UART, SPI Modes 0-3, I2C) + direct --sigrok bridge (100+ protocols)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 2M --rle --trig-fall 0x01 --decode uart --uart-baud 115200
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 20M --rle --trig-fall 0x10 --decode spi --spi-pins 0,1,3,4 --spi-mode 0
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 2M --rle --trig-mask 0x03 --trig-val 0x01 --decode i2c --i2c-pins 0,1
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 20M --rle --trig-rise 0x01 --sigrok "rgb_led_ws281x:din=CH0"

# Hardware signal generator (GPIO0), Qwiic I2C scan (GPIO6/7), and live ADC1 voltmeter (GPIO1)
python3 pc/shrike_cli.py -p /dev/ttyACM0 gen 1m
python3 pc/shrike_cli.py -p /dev/ttyACM0 i2c
python3 pc/shrike_cli.py -p /dev/ttyACM0 volt --watch
```

### Direct Serial Swiss-Army CLI
Open any serial terminal (`115200 8N1`, no line ending needed) and press:
- `S` — Print status (`Shrike-Fi LA v2.5 | FPGA=0xA0 | CLK=20MHz | RAM=256B+RLE | GEN=OFF`)
- `G` — Cycle hardware signal generator (`OFF` → `10 kHz` → `100 kHz` → `1 MHz`)
- `F` — Measure frequency on `CH0` while preserving generator output
- `I` — 9-clock I2C bus-unstick + scan `0x08..0x77` on Qwiic (`GPIO6=SCL, GPIO7=SDA`)
- `V` — Read eFuse-calibrated DC voltage in mV on header `GPIO1` (`ADC1_CH0`)
- `?` — Print quick command help

---

## Hardware Engineering Notes

- **FPGA Utilisation (`SLG47910V`)**: `325/560` SLG_LUT (58%), `220/1120` SLG_FF (19%), `16/40` SLG_RAM (40%), `69/560` SLG_CARRY (12%), `0` unmapped (`100.0%` coverage). Strict worst-case STA: **`24.33 MHz` RCworst / `45.41 MHz` Typical** (PMOD) and **`22.88 MHz` RCworst / `42.96 MHz` Typical** (side header).
- **Verified Endurance & Throughput**: `0 / 1,000` timeouts & `0 / 1,000` bit errors across `256,000` consecutive bytes over Native USB (**`579.5 cap/s`**, **`1.59 ms` p50**, **`144.9 KB/s`**); **`+0.000%`** frequency error across `10 kHz–500 kHz` via crystal `X1`.
- **Why Distributed LUTRAM (`SLG_RAM`) instead of `SLG_BRAM`?**
  During live silicon bring-up on the Shrike-Fi, `SLG_BRAM` bitstreams packed by `forgefpga-flow` read back `0x00` even when timing closed and `HEADER_320/321` were cleared, whereas `SLG_RAM` (distributed LUTRAM) worked 100% reliably on the first try at up to 40+ MHz. Once `SLG_BRAM` hardware packing is resolved upstream in `forgefpga-flow`, switching `mem` back to `SLG_BRAM` will unlock the full 4,096-byte raw burst buffer with a 1-line RTL change.

---

## License

[MIT](LICENSE)
