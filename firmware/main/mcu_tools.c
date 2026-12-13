#include "mcu_tools.h"

#include <stdio.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_rom_sys.h"

static adc_oneshot_unit_handle_t s_adc_handle = NULL;
static adc_cali_handle_t s_adc_cali = NULL;

static void i2c_bus_unstick_9clk(void) {
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << SHRIKE_QWIIC_SCL_PIN) | (1ULL << SHRIKE_QWIIC_SDA_PIN),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    gpio_set_level(SHRIKE_QWIIC_SDA_PIN, 1);
    gpio_set_level(SHRIKE_QWIIC_SCL_PIN, 1);
    esp_rom_delay_us(10);

    // If SDA is held low by a stuck slave, clock SCL 9 times + STOP
    if (gpio_get_level(SHRIKE_QWIIC_SDA_PIN) == 0) {
        for (int i = 0; i < 9; i++) {
            gpio_set_level(SHRIKE_QWIIC_SCL_PIN, 0);
            esp_rom_delay_us(10);
            gpio_set_level(SHRIKE_QWIIC_SCL_PIN, 1);
            esp_rom_delay_us(10);
        }
        gpio_set_level(SHRIKE_QWIIC_SDA_PIN, 0);
        esp_rom_delay_us(10);
        gpio_set_level(SHRIKE_QWIIC_SDA_PIN, 1);
        esp_rom_delay_us(10);
    }
}

void mcu_qwiic_i2c_scan(char *out_buf, size_t out_sz) {
    i2c_bus_unstick_9clk();

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = SHRIKE_QWIIC_SDA_PIN,
        .scl_io_num = SHRIKE_QWIIC_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus = NULL;
    if (i2c_new_master_bus(&bus_cfg, &bus) != ESP_OK) {
        snprintf(out_buf, out_sz, "I2C(Qwiic GPIO6/7): init error\r\n");
        return;
    }

    int pos = snprintf(out_buf, out_sz, "I2C(Qwiic GPIO6/7):");
    int found = 0;
    for (uint8_t addr = 0x08; addr <= 0x77; addr++) {
        if (i2c_master_probe(bus, addr, 15) == ESP_OK) {
            if (pos < (int)out_sz - 12) {
                pos += snprintf(out_buf + pos, out_sz - (size_t)pos, " 0x%02X", addr);
            }
            found++;
        }
    }
    if (found == 0 && pos < (int)out_sz - 16) {
        pos += snprintf(out_buf + pos, out_sz - (size_t)pos, " none");
    }
    snprintf(out_buf + pos, out_sz - (size_t)pos, " (%d found)\r\n", found);

    i2c_del_master_bus(bus);
}

int mcu_adc_read_mv(void) {
    if (!s_adc_handle) {
        adc_oneshot_unit_init_cfg_t unit_cfg = {
            .unit_id = ADC_UNIT_1,
        };
        if (adc_oneshot_new_unit(&unit_cfg, &s_adc_handle) != ESP_OK) {
            return -1;
        }
        adc_oneshot_chan_cfg_t chan_cfg = {
            .bitwidth = ADC_BITWIDTH_DEFAULT,
            .atten = ADC_ATTEN_DB_12,
        };
        adc_oneshot_config_channel(s_adc_handle, ADC_CHANNEL_0, &chan_cfg);
        adc_cali_curve_fitting_config_t cali_cfg = {
            .unit_id = ADC_UNIT_1,
            .chan = ADC_CHANNEL_0,
            .atten = ADC_ATTEN_DB_12,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_adc_cali) != ESP_OK) {
            s_adc_cali = NULL;
        }
    }

    int sum = 0;
    for (int i = 0; i < 8; i++) {
        int raw = 0;
        if (adc_oneshot_read(s_adc_handle, ADC_CHANNEL_0, &raw) == ESP_OK) {
            sum += raw;
        }
    }
    int avg = sum / 8;
    int mv = 0;
    if (s_adc_cali && adc_cali_raw_to_voltage(s_adc_cali, avg, &mv) == ESP_OK) {
        return mv;
    }
    return (avg * 3100) / 4095;
}
