# Protocol Sniffing & Decoding Guide (Shrike-Fi Logic Analyzer)

All protocols below run at **3.3 V logic max** (`SLG47910V` is **not** 5 V tolerant; use a level shifter or resistor divider for 5 V targets, and always connect `GND` to the target board).

---

## Channel Wiring Reference

| Channel | Default PMOD `J6` (`PINOUT=pmod`) | Side Header `J5` (`PINOUT=side`) |
| :---: | :---: | :---: |
| **`CH0`** | `F_IO8` (`GPIO8`, Pin 6) | **`F_IO17`** (`GPIO17`, Pin 14) |
| **`CH1`** | `F_IO9` (`GPIO9`, Pin 5) | **`F_IO18`** (`GPIO18`, Pin 15) |
| **`CH2`** | `F_IO10` (`GPIO10`, Pin 8) | **`F_IO0`** (`GPIO0`, Pin 16) |
| **`CH3`** | `F_IO11` (`GPIO11`, Pin 7) | **`F_IO1`** (`GPIO1`, Pin 17) |
| **`CH4`** | `F_IO12` (`GPIO12`, Pin 10) | **`F_IO7`** (`GPIO7`, Pin 18) |
| **`CH5–CH7`** | `F_IO13–F_IO15` (`GPIO13–15`) | `F_IO8–F_IO10` (PMOD) |

---

## Protocol Matrix & Copy-Paste Commands

Use `python3 pc/shrike_cli.py -p /dev/ttyACM0 capture ...` — built-in `--decode` handles `uart`/`spi`/`i2c` with zero external dependencies, and `--sigrok "<decoder>"` pipes directly into **`sigrok-cli`** ([scripts/run_sigrok.sh](../scripts/run_sigrok.sh)) for all **100+ `libsigrokdecode` protocols**.

### 1-Wire Protocols (`CH0`)
**Supported:** UART (TX or RX), Dallas 1-Wire (DS18B20 / iButton), WS2812B / NeoPixel RGB LEDs, DHT11 / DHT22 (AM230x), IR Remote (NEC, RC-5, Sony SIRC), PWM / Servo / DShot, Pulse Width & Frequency.
**Max Reliable Speed:** UART up to **2–5 Mbps**; PWM/Frequency up to **< 10 MHz** (crystal-locked `+0.000%` error).

```bash
# UART (115200, 921600, or 2000000 baud) — built-in or sigrok
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 2M --rle --trig-fall 0x01 --pre 5 \
  --decode uart --uart-ch 0 --uart-baud 115200

# Dallas 1-Wire (DS18B20 / iButton)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 1M --rle --trig-fall 0x01 --pre 5 \
  --sigrok "onewire_link:owr=CH0"

# WS2812B / NeoPixel RGB LEDs (800 kHz)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 20M --rle --trig-rise 0x01 --pre 5 \
  --sigrok "rgb_led_ws281x:din=CH0" --sigrok-ann "rgb_led_ws281x=rgb"

# DHT11 / DHT22 / AM2302 Humidity & Temperature
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 500K --rle --trig-fall 0x01 --pre 5 \
  --sigrok "am230x:sda=CH0"

# IR Remote (demodulated TSOP receiver: NEC / RC-5)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 100K --rle --trig-fall 0x01 --pre 5 \
  --sigrok "ir_nec:ir=CH0"
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 100K --rle --trig-fall 0x01 --pre 5 \
  --sigrok "ir_rc5:ir=CH0"

# PWM / Servo / Pulse Width & Frequency (raw mode for continuous clocks)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 5M \
  --sigrok "pwm:data=CH0" --sigrok-ann "pwm=duty-cycle"
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 20M \
  --sigrok "timing:data=CH0" --sigrok-ann "timing=time"
```

---

### 2-Wire Protocols (`CH0`, `CH1`)
**Supported:** Full-Duplex UART (`TX` + `RX`), I2C / SMBus (`SCL` + `SDA` — requires external 4.7 kΩ pull-ups on the bus), CAN (`TX`/`RX` on MCU side of transceiver), SWD (`SWCLK` + `SWDIO`), PS/2, Quadrature Encoder (`A` + `B`), RS-485 / Modbus RTU.
**Max Reliable Speed:** I2C **100 kHz / 400 kHz / 1 MHz**; SWD / CAN up to **5 MHz**.

```bash
# Full-Duplex UART (TX=CH0, RX=CH1)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 2M --rle --trig-fall 0x01 --pre 5 \
  --sigrok "uart:tx=CH0:rx=CH1:baudrate=115200:format=ascii"

# I2C / SMBus (SCL=CH0, SDA=CH1 — trigger on START: SCL=1, SDA=0)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 2M --rle --trig-mask 0x03 --trig-val 0x01 --pre 5 \
  --decode i2c --i2c-pins 0,1 --sigrok "i2c:scl=CH0:sda=CH1"

# CAN (MCU logic-level TX/RX, 500 kbps)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 5M --rle --trig-fall 0x01 --pre 5 \
  --sigrok "can:can_rx=CH0:nominal_bitrate=500000"

# ARM SWD (SWCLK=CH0, SWDIO=CH1)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 20M --rle --trig-rise 0x01 --pre 5 \
  --sigrok "swd:swclk=CH0:swdio=CH1"

# PS/2 Keyboard / Mouse (CLK=CH0, DATA=CH1)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 500K --rle --trig-fall 0x01 --pre 5 \
  --sigrok "ps2:clk=CH0:data=CH1"

# Quadrature / Rotary Encoder (A=CH0, B=CH1)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 1M --rle --trig-rise 0x01 --pre 5 \
  --sigrok "graycode:d0=CH0:d1=CH1"

# Modbus RTU (RS-485 transceiver RO/DI on CH0)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 1M --rle --trig-fall 0x01 --pre 5 \
  --sigrok "uart:rx=CH0:baudrate=9600" -o modbus.sr
```

---

### 3-Wire Protocols (`CH0`, `CH1`, `CH2`)
**Supported:** I2S Audio (`BCLK`, `WS`/`LRCLK`, `SD`), 3-Wire SPI (no CS or half-duplex), Stepper Driver (`STEP`, `DIR`, `EN`), UART + Flow Control / Reset.
**Max Reliable Speed:** Up to **5 MHz** clock.

```bash
# I2S Digital Audio (BCLK=CH0, WS=CH1, SD=CH2)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 10M --rle --trig-rise 0x02 --pre 5 \
  --sigrok "i2s:sck=CH0:ws=CH1:sd=CH2"

# Stepper Motor Driver (STEP=CH0, DIR=CH1)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 1M --rle --trig-rise 0x01 --pre 5 \
  --sigrok "stepper_motor:step=CH0:dir=CH1"
```

---

### 4-Wire Protocols (`CH0`, `CH1`, `CH3`, `CH4` on Side Header — or `CH0–CH3` on PMOD)
**Supported:** Full-Duplex 4-Wire SPI (`SCK`, `MOSI`, `MISO`, `CS`) — SPI Flash, SD Card (SPI mode), NRF24L01, OLED/TFT displays, LoRa SX127x/SX126x, MCP2515 CAN; JTAG (`TCK`, `TMS`, `TDI`, `TDO`).
**Max Reliable Speed:** Up to **5.0 MHz** SPI / JTAG (**verified live** bit-perfect at 20 MSPS with RLE!).

```bash
# Full-Duplex 4-Wire SPI (Modes 0..3; example uses side-header SCK=0, MOSI=1, MISO=3, CS=4)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 20M --rle --trig-fall 0x10 --pre 5 \
  --decode spi --spi-pins 0,1,3,4 --spi-mode 0 \
  --sigrok "spi:clk=CH0:mosi=CH1:miso=CH3:cs=CH4" --sigrok-ann "spi=mosi-data" \
  -o spi_capture.sr

# SPI Flash / SD Card (SPI mode) — stack decoders in sigrok-cli / PulseView
./scripts/run_sigrok.sh -i spi_capture.sr \
  -P spi:clk=CH0:mosi=CH1:miso=CH3:cs=CH4,spiflash

# JTAG (TCK=CH0, TMS=CH1, TDI=CH3, TDO=CH4)
python3 pc/shrike_cli.py -p /dev/ttyACM0 capture -r 20M --rle --trig-rise 0x01 --pre 5 \
  --sigrok "jtag:tck=CH0:tms=CH1:tdi=CH3:tdo=CH4"
```

---

## Automated Verification
Run all 8 protocol suites (`PWM`, `UART`, `WS2812B`, `1-Wire`, `IR NEC`, `I2C`, `I2S`, `SPI Modes 0–3`) end-to-end against both `shrike_cli.py` and `sigrok-cli`:
```bash
python3 tests/test_protocols_sr.py
```
