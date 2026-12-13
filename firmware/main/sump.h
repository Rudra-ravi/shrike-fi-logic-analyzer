#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SUMP_MAX_SAMPLES     256
#define SUMP_BASE_CLOCK_HZ   100000000U // libsigrok OLS always computes 0x80 divider from 100 MHz
#define SUMP_MAX_SAMPLE_RATE 20000000U  // 20 MHz SLG_PLL clock (strict RCworst timing closure)

typedef struct {
    uint16_t divider;       // FPGA clock divider: fs = 25 MHz / (divider + 1)
    uint16_t read_count;    // Total bytes requested (4..256)
    uint16_t delay_count;   // Post-trigger bytes (1..512)
    uint8_t  trig_mask;     // Stage 0 level trigger mask
    uint8_t  trig_val;      // Stage 0 level trigger value
    uint8_t  trig_rise;     // Rising-edge trigger mask
    uint8_t  trig_fall;     // Falling-edge trigger mask
    uint32_t flags;         // SUMP flags register
    bool     rle_mode;      // Native SUMP RLE flag (flags bit 8)
    bool     test_mode;     // Internal FPGA counter test pattern
} sump_config_t;

typedef void (*sump_write_fn)(const uint8_t *data, size_t len, void *ctx);
typedef bool (*sump_capture_fn)(const sump_config_t *cfg, uint8_t *chronological_out, void *ctx);
typedef void (*sump_aux_fn)(uint8_t ascii_cmd, void *ctx);

typedef struct {
    sump_config_t   cfg;
    uint8_t         cmd_buf[5];
    uint8_t         cmd_pos;
    uint8_t         cmd_expected;
    sump_write_fn   write_fn;
    sump_capture_fn capture_fn;
    sump_aux_fn     aux_fn;
    void           *user_ctx;
} sump_ctx_t;

void sump_init(sump_ctx_t *s, sump_write_fn write_fn, sump_capture_fn capture_fn,
               sump_aux_fn aux_fn, void *user_ctx);
void sump_reset(sump_ctx_t *s);
void sump_feed_byte(sump_ctx_t *s, uint8_t b);
