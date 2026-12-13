#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../firmware/main/sump.h"

static uint8_t tx_buf[8192];
static size_t  tx_len = 0;

static void mock_write(const uint8_t *data, size_t len, void *ctx) {
    (void)ctx;
    assert(tx_len + len <= sizeof(tx_buf));
    memcpy(tx_buf + tx_len, data, len);
    tx_len += len;
}

static sump_config_t last_cfg;
static bool mock_abort_next = false;
static bool mock_capture(const sump_config_t *cfg, uint8_t *out, void *ctx) {
    (void)ctx;
    last_cfg = *cfg;
    if (mock_abort_next) {
        mock_abort_next = false;
        return false;
    }
    for (uint16_t i = 0; i < cfg->read_count; i++) {
        out[i] = (uint8_t)(i & 0xFF);
    }
    return true;
}

static void feed_bytes(sump_ctx_t *s, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) sump_feed_byte(s, data[i]);
}

int main(void) {
    sump_ctx_t s;
    sump_init(&s, mock_write, mock_capture, NULL, NULL);

    // 1. 5x RESET + ID query
    const uint8_t reset_id[] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x02 };
    tx_len = 0;
    feed_bytes(&s, reset_id, sizeof(reset_id));
    assert(tx_len == 4 && memcmp(tx_buf, "1ALS", 4) == 0);
    printf("[PASS] SUMP ID = \"1ALS\"\n");

    // 2. Metadata query
    tx_len = 0;
    sump_feed_byte(&s, 0x04);
    assert(tx_len > 20 && tx_buf[0] == 0x01 && tx_buf[tx_len - 1] == 0x00);
    assert(strstr((const char *)(tx_buf + 1), "Shrike-Fi Logic Analyzer") != NULL);
    printf("[PASS] SUMP Metadata (%zu bytes)\n", tx_len);

    // 3. libsigrok 100 MHz -> 20 MHz divider math:
    //    Target 20 MHz -> libsigrok sends div_100m = (100M/20M)-1 = 4 -> fpga_div = 0
    //    Target 10 MHz -> libsigrok sends div_100m = (100M/10M)-1 = 9 -> fpga_div = 1
    //    Target  1 MHz -> libsigrok sends div_100m = (100M/1M)-1 = 99 -> fpga_div = 19
    const uint8_t div_20m[] = { 0x80, 4, 0, 0, 0, 0x81, 3, 0, 1, 0, 0x01 };
    tx_len = 0;
    feed_bytes(&s, div_20m, sizeof(div_20m));
    assert(last_cfg.divider == 0 && last_cfg.read_count == 16 && last_cfg.delay_count == 8);
    for (int i = 0; i < 16; i++) assert(tx_buf[i] == (uint8_t)(15 - i));

    const uint8_t div_10m[] = { 0x80, 9, 0, 0, 0, 0x01 };
    tx_len = 0;
    feed_bytes(&s, div_10m, sizeof(div_10m));
    assert(last_cfg.divider == 1);

    const uint8_t div_1m[] = { 0x80, 99, 0, 0, 0, 0x01 };
    tx_len = 0;
    feed_bytes(&s, div_1m, sizeof(div_1m));
    assert(last_cfg.divider == 19);
    printf("[PASS] libsigrok 100MHz->20MHz divider mapping (20M->0, 10M->1, 1M->19)\n");

    // 4. Overflow/boundary clamping & fuzzing unknown long commands
    const uint8_t fuzz[] = {
        0x80, 0xFF, 0xFF, 0xFF, 0x00, // huge divider -> clamp 4095
        0x81, 0xFF, 0xFF, 0xFF, 0xFF, // huge count -> clamp 256
        0x82, 0x38, 0x01, 0x00, 0x00, // FLAG_RLE enabled
        0xC2, 0x00, 0x0F, 0xF0, 0xEE, // Shrike-tagged rise=0x0F, fall=0xF0
        0xFE, 0x11, 0x22, 0x33, 0x44, // unknown long command (must consume 4 bytes)
        0x01
    };
    tx_len = 0;
    feed_bytes(&s, fuzz, sizeof(fuzz));
    assert(last_cfg.divider == 0x0FFF);
    assert(last_cfg.read_count == 256 && last_cfg.delay_count == 256);
    assert(last_cfg.rle_mode == true);
    assert(last_cfg.trig_rise == 0x0F && last_cfg.trig_fall == 0xF0);
    assert(tx_len == 256);
    // Standard libsigrok 0xC2 (without 0xEE tag) must NOT set edge masks
    const uint8_t ols_c2[] = { 0xC2, 0x12, 0x34, 0x56, 0x08, 0x01 };
    tx_len = 0;
    feed_bytes(&s, ols_c2, sizeof(ols_c2));
    assert(last_cfg.trig_rise == 0 && last_cfg.trig_fall == 0 && tx_len == 256);
    printf("[PASS] Boundary clamping, RLE/edge flags & unknown-opcode fuzzing\n");

    // 5. Aborted capture must emit 0 bytes (no stale zero flood on 0x00 abort)
    tx_len = 0;
    mock_abort_next = true;
    sump_feed_byte(&s, 0x01);
    assert(tx_len == 0);
    printf("[PASS] Aborted capture emits 0 bytes (clean stream recovery)\n");

    printf("=== ALL SUMP ASAN/UBSAN PROTOCOL TESTS PASSED ===\n");
    return 0;
}
