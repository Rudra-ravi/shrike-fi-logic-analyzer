#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "fpga_bridge.h"
#include "mcu_tools.h"
#include "sump.h"

static const char *TAG = "shrike_la";

typedef enum {
    PORT_USB = 0,
    PORT_UART0 = 1,
} active_port_t;

static active_port_t s_active_port = PORT_USB;
static uint8_t s_raw_ram[FPGA_RAM_SIZE];

// Signal generator presets on GPIO0 (20 MHz / (2*(div+1)))
typedef struct {
    const char *label;
    bool        en;
    bool        prbs;
    uint16_t    div;
} gen_preset_t;

static const gen_preset_t s_gen_presets[] = {
    { "OFF",      false, false, 0   },
    { "10 kHz",   true,  false, 999 },
    { "100 kHz",  true,  false, 99  },
    { "1 MHz",    true,  false, 9   },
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
    char out[192];
    const gen_preset_t *gp = &s_gen_presets[s_gen_idx];

    switch (cmd) {
        case 'F': {
            uint32_t hz = 0;
            fpga_read_freq_hz(&hz, gp->en, gp->prbs);
            snprintf(out, sizeof(out), "FREQ=%lu Hz\r\n", (unsigned long)hz);
            transport_puts(out);
            break;
        }
        case 'G': {
            s_gen_idx = (s_gen_idx + 1) % (sizeof(s_gen_presets) / sizeof(s_gen_presets[0]));
            gp = &s_gen_presets[s_gen_idx];
            fpga_set_generator(gp->en, gp->prbs, gp->div);
            snprintf(out, sizeof(out), "GEN=%s (GPIO0)\r\n", gp->label);
            transport_puts(out);
            break;
        }
        case 'I': {
            mcu_qwiic_i2c_scan(out, sizeof(out));
            transport_puts(out);
            break;
        }
        case 'V': {
            int mv = mcu_adc_read_mv();
            snprintf(out, sizeof(out), "ADC(GPIO1)=%d mV\r\n", mv);
            transport_puts(out);
            break;
        }
        case 'S': {
            uint8_t st = 0;
            fpga_read_status(&st);
            snprintf(out, sizeof(out),
                     "Shrike-Fi LA v2.5 | FPGA=0x%02X | CLK=20MHz | RAM=256B+RLE | GEN=%s\r\n",
                     st, gp->label);
            transport_puts(out);
            break;
        }
        case '?':
            transport_puts("Shrike-Fi LA v2.5 Thin Bridge: SUMP(ols) + S=Status G=SigGen I=QwiicI2C V=ADC1 F=Freq\r\n");
            break;
        default:
            break;
    }
}

static bool hardware_capture(const sump_config_t *cfg, uint8_t *chronological_out, void *ctx) {
    (void)ctx;
    gpio_set_level(SHRIKE_PIN_MCU_LED, 1);

    const gen_preset_t *gp = &s_gen_presets[s_gen_idx];
    esp_err_t err = fpga_configure(cfg->divider, cfg->trig_mask, cfg->trig_val,
                                   cfg->trig_rise, cfg->trig_fall,
                                   cfg->delay_count, cfg->test_mode, cfg->rle_mode,
                                   gp->en, gp->prbs);
    if (err != ESP_OK) {
        gpio_set_level(SHRIKE_PIN_MCU_LED, 0);
        return false;
    }

    err = fpga_arm(cfg->test_mode, cfg->rle_mode, gp->en, gp->prbs);
    if (err != ESP_OK) {
        gpio_set_level(SHRIKE_PIN_MCU_LED, 0);
        return false;
    }

    // Fast spin-poll for the first 2 ms (20 MHz 256B capture finishes in 12.8 us!),
    // then yield 1 ms ticks while waiting for slow external triggers.
    uint32_t spin = 0;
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
            fpga_soft_reset(gp->en, gp->prbs);
            gpio_set_level(SHRIKE_PIN_MCU_LED, 0);
            return false;
        }
        if (spin < 100) {
            esp_rom_delay_us(20);
            spin++;
        } else {
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }

    uint16_t wr_ptr = 0;
    bool wrapped = false;
    if (fpga_read_wrptr(&wr_ptr, &wrapped) != ESP_OK) {
        gpio_set_level(SHRIKE_PIN_MCU_LED, 0);
        return false;
    }

    if (fpga_read_ram(0, s_raw_ram, FPGA_RAM_SIZE) != ESP_OK) {
        gpio_set_level(SHRIKE_PIN_MCU_LED, 0);
        return false;
    }

    uint16_t count = cfg->read_count;
    if (count > FPGA_RAM_SIZE) count = FPGA_RAM_SIZE;
    uint16_t start = (uint16_t)((wr_ptr + FPGA_RAM_SIZE - count) & 0x00FFU);
    for (uint16_t i = 0; i < count; i++) {
        chronological_out[i] = s_raw_ram[(start + i) & 0x00FFU];
    }

    gpio_set_level(SHRIKE_PIN_MCU_LED, 0);
    return true;
}

void app_main(void) {
    esp_err_t err = fpga_init_and_load();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FPGA init failed (%d)", err);
    }

    ESP_LOGI(TAG, "Shrike-Fi Logic Analyzer v2.5 ready (thin SUMP bridge on USB & UART0 115200)");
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
    uint32_t idle_spins = 0;
    while (true) {
        bool active = false;

        int n_usb = usb_serial_jtag_read_bytes(rx, sizeof(rx), 0);
        if (n_usb > 0) {
            s_active_port = PORT_USB;
            active = true;
            for (int i = 0; i < n_usb; i++) {
                sump_feed_byte(&sump, rx[i]);
            }
        }

        int n_uart = uart_read_bytes(UART_NUM_0, rx, sizeof(rx), 0);
        if (n_uart > 0) {
            s_active_port = PORT_UART0;
            active = true;
            for (int i = 0; i < n_uart; i++) {
                sump_feed_byte(&sump, rx[i]);
            }
        }

        if (active) {
            idle_spins = 0;
        } else if (idle_spins < 25) {
            esp_rom_delay_us(20);
            idle_spins++;
        } else {
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }
}
