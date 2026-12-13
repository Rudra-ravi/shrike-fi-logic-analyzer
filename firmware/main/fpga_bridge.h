#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

// Shrike-Fi v1_r0.3 ESP32-S3 <-> Renesas SLG47910V Pinout
#define SHRIKE_PIN_FPGA_PWR   8
#define SHRIKE_PIN_FPGA_EN    9
#define SHRIKE_PIN_SPI_CS     10
#define SHRIKE_PIN_SPI_MOSI   11
#define SHRIKE_PIN_SPI_SCK    12
#define SHRIKE_PIN_SPI_MISO   13
#define SHRIKE_PIN_MCU_LED    21

#define FPGA_RAM_SIZE         256
#define FPGA_CLOCK_HZ         25000000U

#define FPGA_STATUS_MAGIC     0xA0
#define FPGA_STATUS_ARMED     0x01
#define FPGA_STATUS_TRIGGERED 0x02
#define FPGA_STATUS_DONE      0x04
#define FPGA_STATUS_RLE       0x08

esp_err_t fpga_init_and_load(void);
esp_err_t fpga_soft_reset(bool gen_en, bool gen_prbs);

esp_err_t fpga_configure(uint16_t divider, uint8_t trig_mask, uint8_t trig_val,
                         uint8_t trig_rise, uint8_t trig_fall,
                         uint16_t post_cnt, bool test_mode, bool rle_mode,
                         bool gen_en, bool gen_prbs);

esp_err_t fpga_arm(bool test_mode, bool rle_mode, bool gen_en, bool gen_prbs);
esp_err_t fpga_set_generator(bool enable, bool prbs, uint16_t div);
esp_err_t fpga_read_status(uint8_t *status_out);
esp_err_t fpga_read_wrptr(uint16_t *wrptr_out, bool *wrapped_out);
esp_err_t fpga_read_freq_hz(uint32_t *freq_hz_out, bool gen_en, bool gen_prbs);
esp_err_t fpga_read_ram(uint16_t start_addr, uint8_t *dst, size_t len);
