#include "fpga_bridge.h"

#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "fpga_bridge";

extern const uint8_t bitstream_spi_bin_start[] asm("_binary_bitstream_spi_bin_start");
extern const uint8_t bitstream_spi_bin_end[]   asm("_binary_bitstream_spi_bin_end");

static spi_device_handle_t s_spi_cfg = NULL;
static spi_device_handle_t s_spi_run = NULL;
static esp_err_t fpga_xfer(const uint8_t *tx, uint8_t *rx, size_t len);

static void fpga_hw_reset(void) {
    gpio_set_level(SHRIKE_PIN_SPI_CS, 0);
    gpio_set_level(SHRIKE_PIN_FPGA_EN, 0);
    gpio_set_level(SHRIKE_PIN_FPGA_PWR, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level(SHRIKE_PIN_FPGA_EN, 1);
    gpio_set_level(SHRIKE_PIN_FPGA_PWR, 1);
    vTaskDelay(pdMS_TO_TICKS(100));
}

static esp_err_t fpga_stream_bitstream(void) {
    const size_t total = (size_t)(bitstream_spi_bin_end - bitstream_spi_bin_start);
    ESP_LOGI(TAG, "Loading SLG47910 v2.1 bitstream (%u bytes)...", (unsigned)total);

    fpga_hw_reset();
    vTaskDelay(pdMS_TO_TICKS(500));

    gpio_set_level(SHRIKE_PIN_SPI_CS, 1);
    esp_rom_delay_us(2000);
    gpio_set_level(SHRIKE_PIN_SPI_CS, 0);

    const size_t chunk = 4096;
    size_t offset = 0;
    while (offset < total) {
        size_t n = (total - offset > chunk) ? chunk : (total - offset);
        spi_transaction_t t = {
            .length = n * 8,
            .tx_buffer = bitstream_spi_bin_start + offset,
        };
        esp_err_t err = spi_device_polling_transmit(s_spi_cfg, &t);
        if (err != ESP_OK) {
            gpio_set_level(SHRIKE_PIN_SPI_CS, 1);
            return err;
        }
        offset += n;
    }

    gpio_set_level(SHRIKE_PIN_SPI_CS, 1);
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_LOGI(TAG, "Bitstream loaded.");
    return ESP_OK;
}

esp_err_t fpga_init_and_load(void) {
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << SHRIKE_PIN_FPGA_PWR) |
                        (1ULL << SHRIKE_PIN_FPGA_EN)  |
                        (1ULL << SHRIKE_PIN_SPI_CS)   |
                        (1ULL << SHRIKE_PIN_MCU_LED),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io_conf));
    gpio_set_level(SHRIKE_PIN_SPI_CS, 1);
    gpio_set_level(SHRIKE_PIN_MCU_LED, 0);

    spi_bus_config_t buscfg = {
        .mosi_io_num = SHRIKE_PIN_SPI_MOSI,
        .miso_io_num = SHRIKE_PIN_SPI_MISO,
        .sclk_io_num = SHRIKE_PIN_SPI_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096 + 16,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));

    spi_device_interface_config_t cfg_dev = {
        .clock_speed_hz = 1600000,
        .mode = 0,
        .spics_io_num = -1,
        .queue_size = 1,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &cfg_dev, &s_spi_cfg));

    spi_device_interface_config_t run_dev = {
        .clock_speed_hz = 3333333,  // 3.33 MHz (6x oversampling at 20.000 MHz FPGA clock: 0/300 bit errors)
        .mode = 0,
        .spics_io_num = -1,
        .queue_size = 1,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &run_dev, &s_spi_run));

    esp_err_t err = fpga_stream_bitstream();
    if (err != ESP_OK) return err;

    uint8_t st = 0;
    err = fpga_read_status(&st);
    if (err == ESP_OK && (st & 0xF0) == FPGA_STATUS_MAGIC) {
        ESP_LOGI(TAG, "FPGA responding! status=0x%02X", st);
        fpga_configure(4, 0x00, 0x00, 0x00, 0x00, 16, true, false, false, false);
        fpga_arm(true, false, false, false);
        vTaskDelay(pdMS_TO_TICKS(5));
        uint8_t st2 = 0;
        uint16_t wrp = 0;
        bool wrap = false;
        uint8_t sample[8] = {0};
        fpga_read_status(&st2);
        fpga_read_wrptr(&wrp, &wrap);
        fpga_read_ram(0, sample, sizeof(sample));
        ESP_LOGI(TAG, "FPGA self-test: st=0x%02X wr_ptr=%u ram[0..7]=%02X %02X %02X %02X %02X %02X %02X %02X",
                 st2, wrp, sample[0], sample[1], sample[2], sample[3],
                 sample[4], sample[5], sample[6], sample[7]);
        fpga_soft_reset(false, false);
    } else {
        ESP_LOGW(TAG, "Unexpected FPGA status=0x%02X (err=%d)", st, err);
    }
    return err;
}

static esp_err_t fpga_xfer(const uint8_t *tx, uint8_t *rx, size_t len) {
    spi_transaction_t t = {
        .length = len * 8,
        .tx_buffer = tx,
        .rx_buffer = rx,
    };
    gpio_set_level(SHRIKE_PIN_SPI_CS, 0);
    esp_rom_delay_us(1);
    esp_err_t err = spi_device_polling_transmit(s_spi_run, &t);
    esp_rom_delay_us(1);
    gpio_set_level(SHRIKE_PIN_SPI_CS, 1);
    return err;
}

static uint8_t make_ctrl(bool arm, bool rst, bool test_mode, bool rle_mode, bool gen_en, bool gen_prbs) {
    return (uint8_t)((arm ? 0x01 : 0) |
                     (rst ? 0x02 : 0) |
                     (test_mode ? 0x04 : 0) |
                     (rle_mode ? 0x08 : 0) |
                     (gen_en ? 0x10 : 0) |
                     (gen_prbs ? 0x20 : 0));
}

esp_err_t fpga_soft_reset(bool gen_en, bool gen_prbs) {
    uint8_t tx[2] = { 0x01, make_ctrl(false, true, false, false, gen_en, gen_prbs) };
    return fpga_xfer(tx, NULL, sizeof(tx));
}

esp_err_t fpga_configure(uint16_t divider, uint8_t trig_mask, uint8_t trig_val,
                         uint8_t trig_rise, uint8_t trig_fall,
                         uint16_t post_cnt, bool test_mode, bool rle_mode,
                         bool gen_en, bool gen_prbs) {
    if (post_cnt == 0) post_cnt = 1;
    if (post_cnt > FPGA_RAM_SIZE) post_cnt = FPGA_RAM_SIZE;

    uint8_t tx_rst[2]  = { 0x01, make_ctrl(false, true, test_mode, rle_mode, gen_en, gen_prbs) };
    uint8_t tx_div[4]  = { 0x02, 0x00, (uint8_t)(divider >> 8), (uint8_t)(divider & 0xFF) };
    uint8_t tx_mask[2] = { 0x03, trig_mask };
    uint8_t tx_val[2]  = { 0x04, trig_val };
    uint8_t tx_post[3] = { 0x05, (uint8_t)((post_cnt >> 8) & 0x03), (uint8_t)(post_cnt & 0xFF) };
    uint8_t tx_edge[3] = { 0x06, trig_rise, trig_fall };

    esp_err_t err;
    if ((err = fpga_xfer(tx_rst,  NULL, sizeof(tx_rst)))  != ESP_OK) return err;
    if ((err = fpga_xfer(tx_div,  NULL, sizeof(tx_div)))  != ESP_OK) return err;
    if ((err = fpga_xfer(tx_mask, NULL, sizeof(tx_mask))) != ESP_OK) return err;
    if ((err = fpga_xfer(tx_val,  NULL, sizeof(tx_val)))  != ESP_OK) return err;
    if ((err = fpga_xfer(tx_post, NULL, sizeof(tx_post))) != ESP_OK) return err;
    if ((err = fpga_xfer(tx_edge, NULL, sizeof(tx_edge))) != ESP_OK) return err;
    return ESP_OK;
}

esp_err_t fpga_arm(bool test_mode, bool rle_mode, bool gen_en, bool gen_prbs) {
    uint8_t tx[2] = { 0x01, make_ctrl(true, false, test_mode, rle_mode, gen_en, gen_prbs) };
    return fpga_xfer(tx, NULL, sizeof(tx));
}

esp_err_t fpga_set_generator(bool enable, bool prbs, uint16_t div) {
    uint8_t tx_div[3] = { 0x07, (uint8_t)((div >> 8) & 0x0F), (uint8_t)(div & 0xFF) };
    esp_err_t err = fpga_xfer(tx_div, NULL, sizeof(tx_div));
    if (err != ESP_OK) return err;
    uint8_t tx_ctrl[2] = { 0x01, make_ctrl(false, false, false, false, enable, prbs) };
    return fpga_xfer(tx_ctrl, NULL, sizeof(tx_ctrl));
}

esp_err_t fpga_read_status(uint8_t *status_out) {
    uint8_t tx[2] = { 0x10, 0x00 };
    uint8_t rx[2] = { 0, 0 };
    esp_err_t err = fpga_xfer(tx, rx, sizeof(tx));
    if (err == ESP_OK && status_out) *status_out = rx[1];
    return err;
}

esp_err_t fpga_read_wrptr(uint16_t *wrptr_out, bool *wrapped_out) {
    uint8_t tx[3] = { 0x11, 0x00, 0x00 };
    uint8_t rx[3] = { 0, 0, 0 };
    esp_err_t err = fpga_xfer(tx, rx, sizeof(tx));
    if (err == ESP_OK) {
        if (wrapped_out) *wrapped_out = ((rx[1] & 0x80) != 0);
        if (wrptr_out)   *wrptr_out   = (uint16_t)(((rx[1] & 0x01) << 8) | rx[2]);
    }
    return err;
}

esp_err_t fpga_read_freq_hz(uint32_t *freq_hz_out, bool gen_en, bool gen_prbs) {
    // Estimate CH0 frequency from a 256-sample capture at 1 MHz (div=19 @ 20 MHz -> 255 us window)
    if (!freq_hz_out) return ESP_ERR_INVALID_ARG;
    uint8_t buf[FPGA_RAM_SIZE];
    fpga_configure(19, 0x00, 0x00, 0x00, 0x00, FPGA_RAM_SIZE, false, false, gen_en, gen_prbs);
    fpga_arm(false, false, gen_en, gen_prbs);
    vTaskDelay(pdMS_TO_TICKS(3));
    uint8_t st = 0;
    fpga_read_status(&st);
    if (!(st & FPGA_STATUS_DONE)) {
        *freq_hz_out = 0;
        return ESP_OK;
    }
    if (fpga_read_ram(0, buf, sizeof(buf)) != ESP_OK) return ESP_FAIL;
    uint32_t edges = 0;
    for (size_t i = 1; i < sizeof(buf); i++) {
        if ((buf[i] & 1) && !(buf[i - 1] & 1)) edges++;
    }
    *freq_hz_out = (edges * 1000000U) / (FPGA_RAM_SIZE - 1);
    return ESP_OK;
}

esp_err_t fpga_read_ram(uint16_t start_addr, uint8_t *dst, size_t len) {
    if (len == 0 || len > FPGA_RAM_SIZE) return ESP_ERR_INVALID_ARG;

    DMA_ATTR static uint8_t s_tx[4 + FPGA_RAM_SIZE];
    DMA_ATTR static uint8_t s_rx[4 + FPGA_RAM_SIZE];

    memset(s_tx, 0, 4 + len);
    s_tx[0] = 0x20;
    s_tx[1] = (uint8_t)((start_addr >> 8) & 0x01);
    s_tx[2] = (uint8_t)(start_addr & 0xFF);
    s_tx[3] = 0x00; // dummy byte

    esp_err_t err = fpga_xfer(s_tx, s_rx, 4 + len);
    if (err == ESP_OK) {
        memcpy(dst, s_rx + 4, len);
    }
    return err;
}
