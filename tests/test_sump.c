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
static bool mock_capture(const sump_config_t *cfg, uint8_t *out, void *ctx) {
    (void)ctx;
    last_cfg = *cfg;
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
    assert(tx_len == 4);
    assert(memcmp(tx_buf, "1ALS", 4) == 0);
    printf("[PASS] SUMP ID = \"1ALS\"\n");

    // 2. Metadata query
    tx_len = 0;
    sump_feed_byte(&s, 0x04);
    assert(tx_len > 20);
    assert(tx_buf[0] == 0x01);
    assert(strstr((const char *)(tx_buf + 1), "Shrike-Fi Logic Analyzer") != NULL);
    assert(tx_buf[tx_len - 1] == 0x00);
    printf("[PASS] SUMP Metadata (%zu bytes, terminated with 0x00)\n", tx_len);

    // 3. Configure divider=4 (10 MHz), read_count=16 (raw=3), delay_count=8 (raw=1),
    //    trig_mask=0xFF, trig_val=0xA5, RUN
    const uint8_t cfg_run[] = {
        0x80, 0x04, 0x00, 0x00, 0x00, // divider = 4
        0x81, 0x03, 0x00, 0x01, 0x00, // read=(3+1)*4=16, delay=(1+1)*4=8
        0xC0, 0xFF, 0x00, 0x00, 0x00, // trig_mask = 0xFF
        0xC1, 0xA5, 0x00, 0x00, 0x00, // trig_val  = 0xA5
        0x01                          // RUN
    };
    tx_len = 0;
    feed_bytes(&s, cfg_run, sizeof(cfg_run));
    assert(last_cfg.divider == 4);
    assert(last_cfg.read_count == 16);
    assert(last_cfg.delay_count == 8);
    assert(last_cfg.trig_mask == 0xFF);
    assert(last_cfg.trig_val == 0xA5);
    assert(tx_len == 16);
    // Verify SUMP reverse chronological order: newest (15) first, oldest (0) last
    for (int i = 0; i < 16; i++) {
        assert(tx_buf[i] == (uint8_t)(15 - i));
    }
    printf("[PASS] SUMP Capture config + reverse-order sample stream (16 samples)\n");

    printf("=== ALL SUMP HOST PROTOCOL TESTS PASSED ===\n");
    return 0;
}
