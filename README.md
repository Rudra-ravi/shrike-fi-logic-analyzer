# Shrike-Fi Logic Analyzer (`sigrok` / PulseView)

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Release](https://img.shields.io/github/v/release/Rudra-ravi/shrike-fi-logic-analyzer?label=release&color=brightgreen)](https://github.com/Rudra-ravi/shrike-fi-logic-analyzer/releases)
[![FPGA](https://img.shields.io/badge/FPGA-Renesas%20SLG47910V%20(ForgeFPGA)-orange)](fpga/src/shrike_la_top.v)
[![MCU](https://img.shields.io/badge/MCU-ESP32--S3FN8%20(ESP--IDF)-red)](firmware/main)
[![Protocol](https://img.shields.io/badge/sigrok%20%2F%20PulseView-SUMP%20(ols)%20v2-purple)](docs/PROTOCOLS.md)
[![Toolchain](https://img.shields.io/badge/Toolchain-100%25%20Open--Source%20CLI-success)](scripts/setup_toolchain.sh)

**The first 100% open-source, CLI-built FPGA + ESP32-S3 Logic Analyzer & Swiss-Army-Knife Lab Tool for the [Vicharak Shrike-Fi](https://github.com/vicharak-in/shrike).**

Built with **zero proprietary vendor IDEs** — pure Verilog synthesized and packed into a 46,408-byte **Renesas ForgeFPGA (`SLG47910V`)** bitstream using [`Project-Inkwell/forgefpga-flow`](https://github.com/Project-Inkwell/forgefpga-flow) (`yowasp-yosys` + `nextpnr-himbaechel`), embedded directly into an **ESP-IDF** firmware image for the onboard **ESP32-S3FN8**, and speaking the standard **SUMP (`ols`)** protocol natively to **PulseView**, **`sigrok-cli`**, and our lightweight PC-side CLI ([pc/shrike_cli.py](pc/shrike_cli.py)).

---

## Verified Live Silicon Benchmarks (`v2.5.4`)

| Metric | Measured on Live Shrike-Fi Hardware |
| :--- | :--- |
| **Sample Clock** | **`20.000 MHz`** crystal-locked (`X1` 50 MHz osc on `GPIO2`, `REF_CLK_SEL=1`) — **`+0.000%`** frequency error (`10 kHz–500 kHz`) |
| **Strict Worst-Case STA** | **`24.33 MHz`** RCworst / **`45.41 MHz`** Typical (PMOD) · **`22.88 MHz`** RCworst / **`42.96 MHz`** Typical (Side Header) — *zero `--timing-allow-fail`* |
| **Native USB Throughput** | **`579.5 captures/sec`** · **`1.59 ms`** median latency (`1.47 ms` min) · **`144.9 KB/s`** |
| **Endurance Reliability** | **`0 / 1,000`** timeouts · **`0 / 1,000`** bit errors across `256,000` consecutive bytes |
| **Hardware RLE Depth** | `256×8` LUTRAM expands to **`15,000–32,000+`** samples (`~126×` compression) with zero sample drop at `div=0` |
| **Verified Live Protocols** | **5.0 MHz 4-Wire SPI** (`DE AD BE EF CA FE`), **2.0 Mbps UART** (`SHRIKE_OK!`), **Dallas 1-Wire** (`0xCC 0x44`), **38 kHz IR**, **PWM/Timing** |

---

## Key Features

- **20.000 MHz Crystal-Locked Capture**: `SLG_PLL` (`FBDIV=24, REFDIV=2, POSTDIV1=6, POSTDIV2=5`, exact 100 MHz / 5 SUMP ratio) with `pll_lock` gating, 2-FF input synchronizers, and weak `87 kΩ` (`-pullup 1x`) anti-crosstalk probe inputs.
- **Plug-and-Play `sigrok` / PulseView (`ols`)**: Verified directly with **`sigrok-cli 0.7.2`** (`libsigrok 0.5.2` + `libsigrokdecode 0.5.3`) over either Native USB-Serial/JTAG (`/dev/ttyACM*`) or CH9102X UART0 (`/dev/ttyUSB*`).
- **Two Ready-to-Flash Pinouts**: Full 8-channel **PMOD `J6`** (`PINOUT=pmod`) **and** 5-channel **Side Header `J5`** (`PINOUT=side`) for boards where PMOD `J6` is not soldered.
- **Hardware Trigger Engine**: Level (`mask`/`val`), rising-edge (`trig_rise`), and falling-edge (`trig_fall`) triggers with configurable pre-trigger buffer (`--pre 0..95%`) and clean zero-garbage-byte `0x00` abort recovery.
- **PC-Offloaded Swiss-Army CLI ([pc/shrike_cli.py](pc/shrike_cli.py))**: Full-period frequency & duty-cycle metrology, built-in **UART / SPI (Modes 0–3) / I2C** decoders, **`--sigrok` direct bridge** to all **100+ `libsigrokdecode` protocols**, terminal Unicode waveforms, and **`.sr` / `.vcd` / `.csv`** export.
- **Zero-LUT ESP32-S3 Lab Tools**: Coexists seamlessly with binary SUMP — FPGA square-wave generator (`G`: `OFF` / `10 kHz` / `100 kHz` / `1 MHz`), `CH0` frequency counter (`F`), Qwiic `GPIO6/7` I2C bus scanner + 9-clock unstick (`I`), and eFuse-calibrated `GPIO1` DC voltmeter (`V`).
- **Auto-Configured FPGA on Boot**: Embeds the 46 KB `bitstream_spi.bin` in ESP32-S3 flash (`EMBED_FILES`) and configures the FPGA over SPI2 automatically on every power-up.

---

## Architecture

```mermaid
flowchart LR
    P["Probes (3.3 V Max) - PMOD J6 or Side J5"] --> SYNC
    subgraph FPGA["Renesas ForgeFPGA SLG47910V (20.000 MHz Crystal SLG_PLL)"]
        SYNC["2-FF Sync (-pullup 1x)"] --> DIV["Clock Divider (20 MHz / div)"]
        DIV --> TRIG["Level + Edge Trigger"]
        TRIG --> RLE["Raw / RLE Encoder"]
        RLE --> RAM["256x8 LUTRAM Ring Buffer"]
        RAM --> SPIS["SPI Slave (Mode 0)"]
        SIGGEN["Signal Gen (10k / 100k / 1M)"]
    end
    SIGGEN --> GEN["Signal Gen Out (GPIO0 / GPIO15)"]
    SPIS <-->|"SPI2 @ 3.33 MHz"| SUMP
    subgraph MCU["ESP32-S3FN8 (ESP-IDF)"]
        LOAD["Boot Bitstream Loader (46 KB)"] -.->|"SPI2 Config"| FPGA
        SUMP["SUMP (ols) v2 + Swiss-Army CLI"]
    end
    SUMP <-->|"USB-C (Native USB 580 cap/s or CH9102X)"| PC["PulseView / sigrok-cli / shrike_cli.py"]
```

---

## Supported Protocols (3.3 V Logic Max)

See **[docs/PROTOCOLS.md](docs/PROTOCOLS.md)** for exact wiring, trigger flags, and copy-paste commands for every protocol.

| Wires | Protocols Supported (`shrike_cli.py` + `sigrok-cli` / PulseView) | Max Reliable Speed |
| :---: | :--- | :--- |
| **1 Wire** | UART (TX/RX), Dallas 1-Wire (DS18B20/iButton), WS2812B/NeoPixel, DHT11/DHT22, IR Remote (NEC, RC-5, SIRC), PWM/Servo/DShot, Frequency | UART **2–5 Mbps** · PWM/Freq **< 10 MHz** |
| **2 Wires** | Full-Duplex UART, I2C / SMBus *(with 4.7 kΩ pull-ups)*, CAN (logic-level), SWD, PS/2, Quadrature Encoder, RS-485 / Modbus | I2C **100k–1 MHz** · SWD/CAN **5 MHz** |
| **3 Wires** | I2S Audio (`BCLK`/`WS`/`SD`), 3-Wire SPI, Stepper Driver (`STEP`/`DIR`/`EN`), UART + Flow Control | Up to **5 MHz** clock |
| **4–5 Wires** | Full-Duplex 4-Wire SPI (Modes 0–3: Flash, SD Card, NRF24L01, OLED/TFT, LoRa, MCP2515), JTAG (`TCK`/`TMS`/`TDI`/`TDO`) + Aux/IRQ | Up to **5.0 MHz** *(verified live!)* |

---

## Hardware Pinout (Shrike-Fi v1_r0.3)

Verified against [docs/shrike-fi_schematics.pdf](docs/shrike-fi_schematics.pdf).

### Option A: Default PMOD Connector `J6` (`PINOUT=pmod`)

| Channel | PMOD `J6` Pin | FPGA Pin | Notes |
| :---: | :---: | :---: | :--- |
| **CH0** | Pin 6 | `GPIO8` | Also used by `F` frequency estimator |
| **CH1** | Pin 5 | `GPIO9` | |
| **CH2** | Pin 8 | `GPIO10` | |
| **CH3** | Pin 7 | `GPIO11` | |
| **CH4** | Pin 10 | `GPIO12` | |
| **CH5** | Pin 9 | `GPIO13` | |
| **CH6** | Pin 12 | `GPIO14` | |
| **CH7** | Pin 11 | `GPIO15` | *(Used as RLE count flag in `--rle` mode)* |
| **GND / 3.3 V** | Pins 3–4 / 1–2 | `GND` / `VDD_3V3` | Connect `GND` to DUT ground |

### Option B: Side Header `J5` (`PINOUT=side` — No PMOD Soldering Needed!)

Flash with `make flash PINOUT=side PORT=/dev/ttyACM0` ([fpga/pins/shrike_fi_side.pcf](fpga/pins/shrike_fi_side.pcf)) to map all 5 FPGA pins on side header `J5` directly to `CH0–CH4`:

| Channel | Side Header `J5` Silkscreen | FPGA Pin |
| :---: | :---: | :---: |
| **`CH0`** | **`F_IO17`** | `GPIO17` |
| **`CH1`** | **`F_IO18`** | `GPIO18` |
| **`CH2`** | **`F_IO0`** | `GPIO0` |
| **`CH3`** | **`F_IO1`** | `GPIO1` |
| **`CH4`** | **`F_IO7`** | `GPIO7` |

### Auxiliary & Onboard Pins

| Function | Pin | Notes |
| :--- | :--- | :--- |
| **Signal Generator Out** | FPGA `GPIO0` (`J5` Pin 16, PMOD build) | Loopback to `CH0` for instant self-test |
| **Qwiic I2C Scanner (`I`)** | ESP32 `GPIO6` (SCL) / `GPIO7` (SDA) | Qwiic `J7` with 9-clock bus-unstick |
| **DC Voltmeter (`V`)** | ESP32 `GPIO1` (`ADC1_CH0`) | eFuse-calibrated `0–3.3 V` readout |
| **Status LEDs** | FPGA `GPIO16` (D12) / MCU `GPIO21` (D13) | Active while armed / capturing |

> **Warning:** `SLG47910V` and `ESP32-S3` I/Os are **3.3 V max (NOT 5 V tolerant)**. Always use a level shifter or resistor divider on 5 V signals.

---

## Quick Start (100% CLI)

### Prerequisites
- Linux with `git`, `cmake`, `ninja`, `g++`, `python3`, `pyserial`, `iverilog`, `vvp`
- [ESP-IDF v5.x / v6.x](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/get-started/) (`IDF_PATH` exported or passed to `make`)

### 1. Install the Open-Source FPGA Toolchain
```bash
./scripts/setup_toolchain.sh
```
Clones `Project-Inkwell/forgefpga-flow`, installs `yowasp-yosys 0.71` in `tools/.venv`, and compiles `nextpnr-himbaechel` for `slg47910`.

### 2. Simulate, Synthesize, Test & Flash
```bash
# Run RTL simulation, strict STA FPGA build, ASan/UBSan SUMP tests, and firmware build
make all

# Flash (PMOD J6 default, or add PINOUT=side for J5 side header)
make flash PORT=/dev/ttyACM0
make flash PINOUT=side PORT=/dev/ttyACM0

# Run automated verification suites
python3 tests/hw_test.py /dev/ttyACM0 115200
python3 tests/test_protocols_sr.py
```

---

## Usage: PulseView, `sigrok-cli`, & `shrike_cli.py`

### PulseView (GUI)
1. Plug Shrike-Fi into USB-C (use the **Native USB** port for `580 cap/s` full speed!).
2. **Connect to Device** → Driver: **OpenBench Logic Sniffer & SUMP compatibles (`ols`)**.
3. **Serial Port:** `/dev/ttyACM0` (or `/dev/ttyUSB0`) at `115200` baud → **Scan** → **Shrike-Fi Logic Analyzer**.
4. Enable **RLE** for burst protocols (UART/I2C/SPI/1-Wire), set a trigger, hit **Run**, and add any protocol decoder.

### `sigrok-cli`
Use system `sigrok-cli` or the bundled wrapper [scripts/run_sigrok.sh](scripts/run_sigrok.sh):
```bash
./scripts/run_sigrok.sh -d ols:conn=/dev/ttyACM0:serialcomm=115200/8n1 --scan
./scripts/run_sigrok.sh -d ols:conn=/dev/ttyACM0:serialcomm=115200/8n1 \
  --config samplerate=20MHz:rle=on --samples 256 -o capture.sr
```

### Lightweight PC CLI ([pc/shrike_cli.py](pc/shrike_cli.py))
```bash
# Board info, 20 MHz self-test, Qwiic I2C scan, live DC voltmeter, signal generator
python3 pc/shrike_cli.py -p /dev/ttyACM0 info
python3 pc/shrike_cli.py -p /dev/ttyACM0 selftest
python3 pc/shrike_cli.py -p /dev/ttyACM0 i2c
python3 pc/shrike_cli.py -p /dev/ttyACM0 volt --watch
python3 pc/shrike_cli.py -p /dev/ttyACM0 gen 1m

# Capture + terminal waveform + metrics + built-in decoders + PulseView .sr / GTKWave .vcd / .csv export
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 20M --rle --trig-fall 0x10 --pre 5 \
  --decode spi --spi-pins 0,1,3,4 --spi-mode 0 -o spi.sr

# Pipe directly into any of 100+ sigrok-cli decoders in one command
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 1M --rle --trig-fall 0x01 \
  --sigrok "onewire_link:owr=CH0"
```

### Direct Serial CLI (`115200 8N1`, single-key commands)
`S` (status) · `G` (cycle signal gen `OFF/10k/100k/1M`) · `F` (`CH0` freq) · `I` (Qwiic I2C unstick + scan) · `V` (`GPIO1` DC mV) · `?` (help)

---

## Hardware Engineering Notes & Troubleshooting

- **FPGA Utilisation (`SLG47910V`)**: `325/560` SLG_LUT (58%), `220/1120` SLG_FF (19%), `16/40` SLG_RAM (40%), `69/560` SLG_CARRY (12%), `0` unmapped (`100.0%` coverage).
- **Why `SLG_RAM` (LUTRAM) instead of `SLG_BRAM`?** During silicon bring-up on the Shrike-Fi, `SLG_BRAM` bitstreams packed by `forgefpga-flow` read back `0x00` even with passing timing, whereas distributed `RAM128X1S` (`SLG_RAM`) works 100% reliably on silicon. Once `SLG_BRAM` packing is fixed upstream in `forgefpga-flow`, switching `mem` back to `SLG_BRAM` unlocks 4,096-byte raw burst depth.
- **Why can't 20 MSPS decode a 20 MHz SPI clock?** Reliable logic analysis requires `>= 4×` oversampling (`20 MSPS ÷ 4 = 5.0 MHz` max SPI/I2C/JTAG/SWD clock).
- **I2C stays idle or shows no traffic?** I2C is open-drain — make sure external `4.7 kΩ` pull-up resistors to `3.3 V` are present on `SCL` and `SDA`.

---

## Contributing & License

Pull requests, hardware test reports on other Shrike-Fi revisions, and new protocol recipes in [docs/PROTOCOLS.md](docs/PROTOCOLS.md) are welcome!
Licensed under the [MIT License](LICENSE).
