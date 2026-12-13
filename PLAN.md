# Shrike-Fi Sigrok Logic Analyzer — Architecture & Toolchain Plan

## 1. Target Hardware (Vicharak Shrike-Fi v1_r0.3)

Verified directly from [shrike-fi_schematics.pdf](docs/shrike-fi_schematics.pdf):

- **Host MCU**: Espressif **ESP32-S3FN8** (Dual-core Xtensa LX7 @ 240 MHz, 512 KB SRAM, 8 MB QSPI Flash, Native USB-OTG + CH9102X USB-UART)
- **FPGA**: Renesas **ForgeFPGA SLG47910V** (1,120 × 5-input LUTs, 1,120 DFFs, 32 Kbit / 4 KB embedded BRAM as 8 × 512×8 slices, 50 MHz on-chip oscillator + PLL)
- **MCU ↔ FPGA Interconnect (SPI2 / HSPI)**:
  | Signal | ESP32-S3 Pin | FPGA Pin | Role |
  | :--- | :--- | :--- | :--- |
  | `EN` | `GPIO9` | `EN` (Pin 10) | FPGA Enable / Reset |
  | `PWR` | `GPIO8` | `PWR` (Pin 11) | FPGA Power Enable |
  | `F_SPI_CLK` | `GPIO12` | `GPIO3` | SPI Clock (config + runtime) |
  | `F_SPI_CS` | `GPIO10` | `GPIO4` | SPI Chip Select (active low) |
  | `F_SPI_SI` | `GPIO11` | `GPIO5` | SPI MOSI (MCU → FPGA) |
  | `F_SPI_SO` | `GPIO13` | `GPIO6` | SPI MISO (FPGA → MCU) |
- **Logic Analyzer Probe Header (PMOD J6, 3.3 V logic)**:
  - `CH0..CH7` mapped directly to **`GPIO8..GPIO15`** on the 12-pin PMOD connector (plus 3.3 V and GND).
  - Status LEDs: FPGA `GPIO16` (Armed/Triggered indicator), ESP32-S3 `GPIO21` (USB/SUMP activity).

---

## 2. Complete Open-Source CLI Toolchain (No GUI Required)

| Domain | Toolchain | Purpose |
| :--- | :--- | :--- |
| **FPGA Synthesis** | `yowasp-yosys` (`0.71.0.0.post1285` via Python venv) | Synthesizes Verilog → SLG47910 JSON netlist |
| **FPGA P&R + Bitstream** | `Project-Inkwell/forgefpga-flow` (`nextpnr-himbaechel` + `forgefpga-db`) | Places, routes, checks timing, generates 46,408-byte `bitstream_spi.bin` |
| **FPGA Simulation** | `iverilog` + `vvp` | Automated Verilog testbench verification |
| **MCU Firmware** | **ESP-IDF v6.0.1** (`/home/rudra/esp/esp-idf-v6.0.1`) | Compiles ESP32-S3 firmware with embedded FPGA bitstream (`EMBED_FILES`) |
| **Flashing & Testing** | `idf.py flash` / `esptool.py` + Python SUMP test harness (`sigrok` `ols` protocol) | Flashes ESP32-S3 and validates SUMP commands |

---

## 3. System Architecture

```
  [8x Digital Probes on PMOD GPIO8..15]
                  │
                  ▼
  ┌──────────────────────────────────────────────────────────┐
  │           Renesas ForgeFPGA (SLG47910V @ 50 MHz)         │
  │                                                          │
  │  Input Sync (2-FF) ──▶ Clock Divider (50 MHz / (div+1))  │
  │                             │                            │
  │                             ▼                            │
  │                    Trigger Unit (Mask + Value)           │
  │                             │                            │
  │                             ▼                            │
  │                4,096 × 8-bit BRAM Ring Buffer            │
  │               (Pre-trigger + Post-trigger FSM)           │
  │                             │                            │
  │                             ▼                            │
  │                   SPI Slave Control/Readout              │
  └─────────────────────────────┬────────────────────────────┘
                                │ SPI2 (GPIO10/11/12/13) + EN/PWR (GPIO9/8)
                                ▼
  ┌──────────────────────────────────────────────────────────┐
  │               ESP32-S3FN8 (ESP-IDF Firmware)             │
  │                                                          │
  │  1. On boot: resets FPGA & streams 46,408-byte bitstream │
  │  2. Listens on USB-Serial/JTAG (or UART0) for SUMP cmds  │
  │  3. Translates SUMP divider/trigger/delay → FPGA SPI     │
  │  4. Arms FPGA, waits for DONE, reads BRAM over SPI       │
  │  5. Streams samples back to sigrok / PulseView (`ols`)   │
  └─────────────────────────────┬────────────────────────────┘
                                │ USB-C
                                ▼
                     [sigrok-cli / PulseView]
```

### FPGA Register & SPI Protocol (Mode 0, MSB First)

Single-transaction SPI frames (`CS` low for entire frame):

| Command Byte | Direction | Payload | Description |
| :--- | :--- | :--- | :--- |
| `0x01` | Write | 1 byte `ctrl` | Bit 0 = `ARM`, Bit 1 = `SOFT_RESET`, Bit 2 = `TEST_MODE` (internal counter pattern) |
| `0x02` | Write | 2 bytes `div[15:0]` (BE) | Sample clock divider: $f_s = 50\text{ MHz} / (\text{div} + 1)$ |
| `0x03` | Write | 1 byte `trig_mask` | 1 = bit participates in trigger comparison |
| `0x04` | Write | 1 byte `trig_val` | Expected logic level for masked bits |
| `0x05` | Write | 2 bytes `post_cnt[11:0]` (BE) | Post-trigger samples to capture (1..4095) |
| `0x10` | Read | 1 dummy + 1 status byte | Bit 0=`ARMED`, Bit 1=`TRIGGERED`, Bit 2=`DONE`, Bit 7=`MAGIC_1` (`0xA0 | flags`) |
| `0x11` | Read | 1 dummy + 2 bytes `wr_ptr` | Final BRAM write pointer (for ring-buffer unwrap) |
| `0x20` | Read | 2 bytes `start_addr` + 1 dummy + $N$ bytes | Burst read sequential bytes from 4 KB BRAM |

### Sigrok / PulseView SUMP (`ols`) Protocol Support

- `0x00` Reset
- `0x01` Arm / Run
- `0x02` Query ID → `"1ALS"`
- `0x04` Query Metadata:
  - Device name: `"Shrike-Fi Logic Analyzer"`
  - Firmware version: `"1.0"`
  - Probes: `8`
  - Sample memory: `4096` bytes
  - Max sample rate: `50,000,000` Hz
  - Protocol version: `2`
- `0x80` Set Divider (maps SUMP 100 MHz base divider to 50 MHz FPGA divider)
- `0x81` Set Read & Delay Count (configures sample count & post-trigger delay)
- `0x82` Set Flags (channel groups, test mode)
- `0xC0` / `0xC1` Stage 0 Trigger Mask & Value

---

## 4. Verification Plan

1. **Toolchain Verification**:
   - Build `nextpnr-himbaechel` (`slg47910`) natively + `yowasp-yosys` in local venv.
   - Verify `forgefpga-flow` compiles a design to a 46,408-byte `bitstream_spi.bin` with timing pass at 50 MHz.
   - Verify `ESP-IDF v6.0.1` compiles for `esp32s3`.
2. **FPGA Simulation (`iverilog` + `vvp`)**:
   - Test SPI register write/readback & status magic bits.
   - Test pre-trigger + trigger match + post-trigger capture into BRAM ring buffer.
   - Test burst BRAM readout over SPI and verify exact sample reconstruction.
   - Test built-in `TEST_MODE` counter capture.
3. **FPGA Synthesis & P&R**:
   - Synthesize & P&R `shrike_la_top.v` → confirm LUT/DFF/BRAM usage fits inside SLG47910V and meets 50 MHz timing.
   - Output `bitstream_spi.bin` (46,408 bytes) into `firmware/main/bitstream_spi.bin`.
4. **MCU Firmware Build & SUMP Protocol Test**:
   - Build complete ESP32-S3 ELF/BIN with embedded FPGA bitstream via `idf.py build`.
   - Run automated host-side Python unit test on the SUMP protocol parser/formatter.
