#pragma once

#include <stddef.h>
#include <stdint.h>

// Shrike-Fi v1_r0.3 Qwiic connector (J7): SCL=GPIO6, SDA=GPIO7
#define SHRIKE_QWIIC_SCL_PIN  6
#define SHRIKE_QWIIC_SDA_PIN  7

// Shrike-Fi Header J5 analog input: GPIO1 (ESP32-S3 ADC1_CH0)
#define SHRIKE_ADC_GPIO       1

// Perform 9-clock I2C bus-unstick recovery + scan 0x08..0x77 on Qwiic (GPIO6/7)
void mcu_qwiic_i2c_scan(char *out_buf, size_t out_sz);

// Read DC voltage in mV on header GPIO1 (ADC1_CH0, 0..~3100 mV)
int mcu_adc_read_mv(void);
