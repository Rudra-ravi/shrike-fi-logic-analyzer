#include "sump.h"

#include <string.h>

#define SUMP_CMD_RESET        0x00
#define SUMP_CMD_RUN          0x01
#define SUMP_CMD_ID           0x02
#define SUMP_CMD_SELFTEST     0x03
#define SUMP_CMD_METADATA     0x04

#define SUMP_CMD_SET_DIVIDER  0x80
#define SUMP_CMD_SET_COUNT    0x81
#define SUMP_CMD_SET_FLAGS    0x82
#define SUMP_CMD_TRIG0_MASK   0xC0
#define SUMP_CMD_TRIG0_VAL    0xC1
#define SUMP_CMD_TRIG0_CFG    0xC2

static uint8_t s_capture_buf[SUMP_MAX_SAMPLES];
static uint8_t s_tx_buf[SUMP_MAX_SAMPLES];

void sump_reset(sump_ctx_t *s) {
    s->cfg.divider     = 0;
    s->cfg.read_count  = SUMP_MAX_SAMPLES;
    s->cfg.delay_count = SUMP_MAX_SAMPLES - 1;
    s->cfg.trig_mask   = 0x00;
    s->cfg.trig_val    = 0x00;
    s->cfg.trig_rise   = 0x00;
    s->cfg.trig_fall   = 0x00;
    s->cfg.flags       = 0x00000038;
    s->cfg.rle_mode    = false;
    s->cfg.test_mode   = false;
    s->cmd_pos         = 0;
    s->cmd_expected    = 0;
}

void sump_init(sump_ctx_t *s, sump_write_fn write_fn, sump_capture_fn capture_fn,
               sump_aux_fn aux_fn, void *user_ctx) {
    memset(s, 0, sizeof(*s));
    s->write_fn   = write_fn;
    s->capture_fn = capture_fn;
    s->aux_fn     = aux_fn;
    s->user_ctx   = user_ctx;
    sump_reset(s);
}

static void sump_send_metadata(sump_ctx_t *s) {
    static const uint8_t meta[] = {
        // 0x01: Device name
        0x01, 'S','h','r','i','k','e','-','F','i',' ','L','o','g','i','c',' ','A','n','a','l','y','z','e','r', 0x00,
        // 0x02: FPGA firmware version
        0x02, '2','.','5', 0x00,
        // 0x21: Sample memory (256 bytes = 0x00000100, 32-bit BE)
        0x21, 0x00, 0x00, 0x01, 0x00,
        // 0x23: Max sample rate (20,000,000 Hz = 0x01312D00, 32-bit BE)
        0x23, 0x01, 0x31, 0x2D, 0x00,
        // 0x40: Usable probes (8)
        0x40, 0x08,
        // 0x41: Protocol version (2)
        0x41, 0x02,
        // 0x00: End of metadata
        0x00,
    };
    if (s->write_fn) {
        s->write_fn(meta, sizeof(meta), s->user_ctx);
    }
}

static void sump_execute_capture(sump_ctx_t *s) {
    if (!s->capture_fn || !s->write_fn) return;

    uint16_t count = s->cfg.read_count;
    if (count < 4) count = 4;
    if (count > SUMP_MAX_SAMPLES) count = SUMP_MAX_SAMPLES;

    if (!s->capture_fn(&s->cfg, s_capture_buf, s->user_ctx)) {
        // Capture was aborted (e.g. 0x00 reset while armed); do not emit fake zero bytes!
        return;
    }

    // SUMP expects reverse chronological order (newest first, oldest last)
    for (uint16_t i = 0; i < count; i++) {
        s_tx_buf[i] = s_capture_buf[count - 1 - i];
    }
    s->write_fn(s_tx_buf, count, s->user_ctx);
}

static void sump_handle_long_cmd(sump_ctx_t *s) {
    uint8_t op = s->cmd_buf[0];
    const uint8_t *d = &s->cmd_buf[1];

    switch (op) {
        case SUMP_CMD_SET_DIVIDER: {
            // libsigrok OLS always sends div_100m = (100 MHz / target_rate) - 1.
            // Convert to 20 MHz FPGA divider (exact 5:1 ratio):
            //   fpga_div = round((div_100m + 1) / 5) - 1
            uint32_t div_100m = (uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16);
            uint32_t period_100m = div_100m + 1U;
            uint32_t fpga_period = (period_100m + 2U) / 5U;
            uint32_t fpga_div = (fpga_period > 0U) ? (fpga_period - 1U) : 0U;
            if (fpga_div > 0x0FFFU) fpga_div = 0x0FFFU;
            s->cfg.divider = (uint16_t)fpga_div;
            break;
        }
        case SUMP_CMD_SET_COUNT: {
            uint32_t rc = ((uint32_t)d[0] | ((uint32_t)d[1] << 8)) + 1U;
            uint32_t dc = ((uint32_t)d[2] | ((uint32_t)d[3] << 8)) + 1U;
            rc *= 4U;
            dc *= 4U;
            if (rc > SUMP_MAX_SAMPLES) rc = SUMP_MAX_SAMPLES;
            if (dc > SUMP_MAX_SAMPLES) dc = SUMP_MAX_SAMPLES;
            if (dc < 1) dc = 1;
            s->cfg.read_count  = (uint16_t)rc;
            s->cfg.delay_count = (uint16_t)dc;
            break;
        }
        case SUMP_CMD_SET_FLAGS: {
            s->cfg.flags = (uint32_t)d[0] |
                           ((uint32_t)d[1] << 8) |
                           ((uint32_t)d[2] << 16) |
                           ((uint32_t)d[3] << 24);
            s->cfg.rle_mode  = ((s->cfg.flags & 0x0100U) != 0);
            s->cfg.test_mode = ((s->cfg.flags & 0x0800U) != 0);
            break;
        }
        case SUMP_CMD_TRIG0_MASK:
            s->cfg.trig_mask = d[0];
            break;
        case SUMP_CMD_TRIG0_VAL:
            s->cfg.trig_val = d[0];
            break;
        case SUMP_CMD_TRIG0_CFG:
            // Standard libsigrok OLS sends trigger delay/flags in 0xC2 (d[3] != 0xEE).
            // Only decode Shrike edge-trigger masks when tagged with d[3] == 0xEE so
            // PulseView/sigrok-cli trigger configs never collide with trig_rise/trig_fall.
            if (d[3] == 0xEE) {
                s->cfg.trig_rise = d[1];
                s->cfg.trig_fall = d[2];
            } else {
                s->cfg.trig_rise = 0;
                s->cfg.trig_fall = 0;
            }
            break;
        default:
            break;
    }
}

void sump_feed_byte(sump_ctx_t *s, uint8_t b) {
    if (s->cmd_expected == 0) {
        if (b & 0x80) {
            s->cmd_buf[0]   = b;
            s->cmd_pos      = 1;
            s->cmd_expected = 5;
            return;
        }

        switch (b) {
            case SUMP_CMD_RESET:
                sump_reset(s);
                break;
            case SUMP_CMD_ID: {
                static const uint8_t id[4] = { '1', 'A', 'L', 'S' };
                if (s->write_fn) s->write_fn(id, sizeof(id), s->user_ctx);
                break;
            }
            case SUMP_CMD_METADATA:
                sump_send_metadata(s);
                break;
            case SUMP_CMD_RUN:
                sump_execute_capture(s);
                break;
            case SUMP_CMD_SELFTEST: {
                bool prev = s->cfg.test_mode;
                s->cfg.test_mode = true;
                sump_execute_capture(s);
                s->cfg.test_mode = prev;
                break;
            }
            // Non-SUMP Swiss-Army-Knife ASCII commands ('F', 'G', 'I', 'S', 'V', '?')
            case 'F':
            case 'G':
            case 'I':
            case 'S':
            case 'V':
            case '?':
                if (s->aux_fn) s->aux_fn(b, s->user_ctx);
                break;
            default:
                break;
        }
        return;
    }

    s->cmd_buf[s->cmd_pos++] = b;
    if (s->cmd_pos >= s->cmd_expected) {
        sump_handle_long_cmd(s);
        s->cmd_pos      = 0;
        s->cmd_expected = 0;
    }
}
