#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "fpga_bridge.h"
#include "sump.h"

static const char *TAG = "shrike_la";

typedef enum {
    PORT_USB = 0,
    PORT_UART0 = 1,
} active_port_t;

static active_port_t s_active_port = PORT_USB;
static uint8_t s_raw_ram[FPGA_RAM_SIZE];

// Signal generator presets on GPIO0 (25 MHz / (2*(div+1)))
typedef struct {
    const char *label;
    bool        en;
    uint16_t    div;
} gen_preset_t;

static const gen_preset_t s_gen_presets[] = {
    { "OFF",     false, 0    },
    { "10 kHz",  true,  1249 },
    { "100 kHz", true,  124  },
    { "1 MHz",   true,  12   },
};
static size_t s_gen_idx = 0;

static void transport_write(const uint8_t *data, size_t len, void *ctx) {
    (void)ctx;
    if (s_active_port == PORT_USB) {
        size_t sent = 0;
        while (sent < len) {
            int n = usb_serial_jtag_write_bytes(data + sent, len - sent, pdMS_TO_TICKS(100));
            if (n <= 0) break;
            sent += (size_t)n;
        }
    } else {
        uart_write_bytes(UART_NUM_0, (const char *)data, len);
    }
}

static void transport_puts(const char *str) {
    transport_write((const uint8_t *)str, strlen(str), NULL);
}

static void handle_aux_cmd(uint8_t cmd, void *ctx) {
    (void)ctx;
    char out[128];

    switch (cmd) {
        case 'F': {
            uint32_t hz = 0;
            fpga_read_freq_hz(&hz);
            snprintf(out, sizeof(out), "FREQ=%lu Hz\r\n", (unsigned long)hz);
            transport_puts(out);
            break;
        }
        case 'G': {
            s_gen_idx = (s_gen_idx + 1) % (sizeof(s_gen_presets) / sizeof(s_gen_presets[0]));
            fpga_set_generator(s_gen_presets[s_gen_idx].en, s_gen_presets[s_gen_idx].div);
            snprintf(out, sizeof(out), "GEN=%s (GPIO0)\r\n", s_gen_presets[s_gen_idx].label);
            transport_puts(out);
            break;
        }
        case 'S': {
            uint8_t st = 0;
            uint32_t hz = 0;
            fpga_read_status(&st);
            fpga_read_freq_hz(&hz);
            snprintf(out, sizeof(out),
                     "Shrike-Fi LA v2.0 | FPGA=0x%02X | CLK=25MHz | RAM=128B+RLE | GEN=%s | CH0=%lu Hz\r\n",
                     st, s_gen_presets[s_gen_idx].label, (unsigned long)hz);
            transport_puts(out);
            break;
        }
        case '?':
            transport_puts("Shrike-Fi LA v2.0 CLI: S=Status, F=CH0 Freq(Hz), G=Cycle GPIO0 SigGen (OFF/1k/100k/1M)\r\n");
            break;
        default:
            break;
    }
}

static bool hardware_capture(const sump_config_t *cfg, uint8_t *chronological_out, void *ctx) {
    (void)ctx;
    gpio_set_level(SHRIKE_PIN_MCU_LED, 1);

    bool gen_en = s_gen_presets[s_gen_idx].en;
    esp_err_t err = fpga_configure(cfg->divider, cfg->trig_mask, cfg->trig_val,
                                   cfg->trig_rise, cfg->trig_fall,
                                   cfg->delay_count, cfg->test_mode, cfg->rle_mode, gen_en);
    if (err != ESP_OK) {
        gpio_set_level(SHRIKE_PIN_MCU_LED, 0);
        return false;
    }

    err = fpga_arm(cfg->test_mode, cfg->rle_mode, gen_en);
    if (err != ESP_OK) {
        gpio_set_level(SHRIKE_PIN_MCU_LED, 0);
        return false;
    }

    while (true) {
        uint8_t st = 0;
        if (fpga_read_status(&st) == ESP_OK && (st & FPGA_STATUS_DONE)) {
            break;
        }

        uint8_t peek = 0;
        int got = (s_active_port == PORT_USB)
                      ? usb_serial_jtag_read_bytes(&peek, 1, 0)
                      : uart_read_bytes(UART_NUM_0, &peek, 1, 0);
        if (got > 0 && peek == 0x00) {
            fpga_soft_reset(gen_en);
            gpio_set_level(SHRIKE_PIN_MCU_LED, 0);
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    uint16_t wr_ptr = 0;
    if (fpga_read_wrptr(&wr_ptr) != ESP_OK) {
        gpio_set_level(SHRIKE_PIN_MCU_LED, 0);
        return false;
    }

    if (fpga_read_ram(0, s_raw_ram, FPGA_RAM_SIZE) != ESP_OK) {
        gpio_set_level(SHRIKE_PIN_MCU_LED, 0);
        return false;
    }

    uint16_t count = cfg->read_count;
    if (count > FPGA_RAM_SIZE) count = FPGA_RAM_SIZE;
    uint8_t start = (uint8_t)((wr_ptr + FPGA_RAM_SIZE - count) & 0x7FU);
    for (uint16_t i = 0; i < count; i++) {
        chronological_out[i] = s_raw_ram[(uint8_t)((start + i) & 0x7FU)];
    }

    gpio_set_level(SHRIKE_PIN_MCU_LED, 0);
    return true;
}

void app_main(void) {
    esp_err_t err = fpga_init_and_load();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FPGA init failed (%d)", err);
    }

    ESP_LOGI(TAG, "Shrike-Fi Logic Analyzer v2.0 ready (SUMP + Swiss-Army CLI on USB & UART0 115200)");
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_log_level_set("*", ESP_LOG_NONE);

    usb_serial_jtag_driver_config_t usb_cfg = {
        .rx_buffer_size = 1024,
        .tx_buffer_size = 4096,
    };
    usb_serial_jtag_driver_install(&usb_cfg);

    uart_config_t uart_cfg = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    uart_driver_install(UART_NUM_0, 1024, 4096, 0, NULL, 0);
    uart_param_config(UART_NUM_0, &uart_cfg);

    sump_ctx_t sump;
    sump_init(&sump, transport_write, hardware_capture, handle_aux_cmd, NULL);

    uint8_t rx[64];
    while (true) {
        int n_usb = usb_serial_jtag_read_bytes(rx, sizeof(rx), pdMS_TO_TICKS(5));
        if (n_usb > 0) {
            s_active_port = PORT_USB;
            for (int i = 0; i < n_usb; i++) {
                sump_feed_byte(&sump, rx[i]);
            }
        }

        int n_uart = uart_read_bytes(UART_NUM_0, rx, sizeof(rx), 0);
        if (n_uart > 0) {
            s_active_port = PORT_UART0;
            for (int i = 0; i < n_uart; i++) {
                sump_feed_byte(&sump, rx[i]);
            }
        }
    }
}
