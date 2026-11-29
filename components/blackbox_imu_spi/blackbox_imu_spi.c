#include "blackbox_imu_spi.h"

#include <string.h>
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "bb_imu_spi";

/* ADXL345 Register Map */
#define ADXL345_REG_DEVID           0x00
#define ADXL345_REG_BW_RATE         0x2C
#define ADXL345_REG_POWER_CTL       0x2D
#define ADXL345_REG_DATA_FORMAT     0x31
#define ADXL345_REG_DATAX0          0x32

/* SPI Framing Bits */
#define ADXL345_SPI_READ_BIT        0x80
#define ADXL345_SPI_MULTI_BYTE_BIT  0x40

/* Register Settings */
#define ADXL345_EXPECTED_DEVID      0xE5
#define ADXL345_RATE_100HZ          0x0A /* Output Data Rate = 100 Hz */
#define ADXL345_MEASURE_MODE        0x08 /* Enable measurement mode */
#define ADXL345_FORMAT_FULLRES_16G  0x0B /* FULL_RES=1 (256 LSB/g), +-16g */

#define ADXL345_MIN_CLK_HZ          100000
#define ADXL345_MAX_CLK_HZ          5000000
#define ADXL345_MAX_BURST_BYTES     16U

/* Static DMA-capable internal SRAM transfer buffers (never pass stack buffers to DMA SPI). */
DMA_ATTR static uint8_t s_tx_buf[20];
DMA_ATTR static uint8_t s_rx_buf[20];

static spi_device_handle_t s_spi_dev = NULL;
static spi_host_device_t s_host_id = SPI3_HOST;
static bool s_bus_owned = false;
static bool s_initialized = false;

static esp_err_t adxl345_write_reg(uint8_t reg, uint8_t value)
{
    s_tx_buf[0] = (uint8_t)(reg & 0x3FU);
    s_tx_buf[1] = value;

    spi_transaction_t trans;
    memset(&trans, 0, sizeof(trans));
    trans.length = 16;
    trans.tx_buffer = s_tx_buf;

    return spi_device_polling_transmit(s_spi_dev, &trans);
}

static esp_err_t adxl345_read_regs(uint8_t start_reg, uint8_t *rx_data, size_t len)
{
    if (len == 0U || len > ADXL345_MAX_BURST_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(s_tx_buf, 0, len + 1U);
    memset(s_rx_buf, 0, len + 1U);

    uint8_t cmd = (uint8_t)(start_reg & 0x3FU) | ADXL345_SPI_READ_BIT;
    if (len > 1U) {
        cmd |= ADXL345_SPI_MULTI_BYTE_BIT;
    }
    s_tx_buf[0] = cmd;

    spi_transaction_t trans;
    memset(&trans, 0, sizeof(trans));
    trans.length = (len + 1U) * 8U;
    trans.tx_buffer = s_tx_buf;
    trans.rx_buffer = s_rx_buf;

    esp_err_t err = spi_device_polling_transmit(s_spi_dev, &trans);
    if (err == ESP_OK) {
        memcpy(rx_data, &s_rx_buf[1], len);
    }
    return err;
}

static void adxl345_cleanup_handles(void)
{
    if (s_spi_dev != NULL) {
        (void)spi_bus_remove_device(s_spi_dev);
        s_spi_dev = NULL;
    }
    if (s_bus_owned) {
        (void)spi_bus_free(s_host_id);
        s_bus_owned = false;
    }
}

esp_err_t bb_adxl345_init(const bb_adxl345_config_t *cfg)
{
    if (cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (cfg->host_id != SPI2_HOST && cfg->host_id != SPI3_HOST) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!GPIO_IS_VALID_OUTPUT_GPIO(cfg->cs_io_num)) {
        ESP_LOGE(TAG, "Invalid ADXL345 CS pin: %d", (int)cfg->cs_io_num);
        return ESP_ERR_INVALID_ARG;
    }

    int clk_hz = (cfg->clock_speed_hz > 0) ? cfg->clock_speed_hz : 2000000;
    if (clk_hz < ADXL345_MIN_CLK_HZ || clk_hz > ADXL345_MAX_CLK_HZ) {
        ESP_LOGE(TAG, "Invalid ADXL345 SPI clock: %d Hz (range 100 kHz .. 5 MHz)", clk_hz);
        return ESP_ERR_INVALID_ARG;
    }

    s_host_id = cfg->host_id;
    s_bus_owned = false;

    if (cfg->manage_spi_bus) {
        if (!GPIO_IS_VALID_OUTPUT_GPIO(cfg->mosi_io_num) ||
            !GPIO_IS_VALID_GPIO(cfg->miso_io_num) ||
            !GPIO_IS_VALID_OUTPUT_GPIO(cfg->sclk_io_num)) {
            ESP_LOGE(TAG, "Invalid ADXL345 MOSI/MISO/SCLK pins");
            return ESP_ERR_INVALID_ARG;
        }
        if (cfg->mosi_io_num == cfg->miso_io_num ||
            cfg->mosi_io_num == cfg->sclk_io_num ||
            cfg->mosi_io_num == cfg->cs_io_num ||
            cfg->miso_io_num == cfg->sclk_io_num ||
            cfg->miso_io_num == cfg->cs_io_num ||
            cfg->sclk_io_num == cfg->cs_io_num) {
            ESP_LOGE(TAG, "Duplicate GPIO assignment in ADXL345 SPI config");
            return ESP_ERR_INVALID_ARG;
        }

        spi_bus_config_t bus_cfg;
        memset(&bus_cfg, 0, sizeof(bus_cfg));
        bus_cfg.mosi_io_num = cfg->mosi_io_num;
        bus_cfg.miso_io_num = cfg->miso_io_num;
        bus_cfg.sclk_io_num = cfg->sclk_io_num;
        bus_cfg.quadwp_io_num = -1;
        bus_cfg.quadhd_io_num = -1;
        bus_cfg.max_transfer_sz = 64;

        esp_err_t err = spi_bus_initialize(s_host_id, &bus_cfg, SPI_DMA_CH_AUTO);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "spi_bus_initialize failed (%s)", esp_err_to_name(err));
            return err;
        }
        s_bus_owned = true;
    }

    spi_device_interface_config_t dev_cfg;
    memset(&dev_cfg, 0, sizeof(dev_cfg));
    dev_cfg.clock_speed_hz = clk_hz;
    dev_cfg.mode = 3; /* ADXL345 requires SPI Mode 3 (CPOL=1, CPHA=1) */
    dev_cfg.spics_io_num = cfg->cs_io_num;
    dev_cfg.queue_size = 1;

    esp_err_t err = spi_bus_add_device(s_host_id, &dev_cfg, &s_spi_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_add_device failed (%s)", esp_err_to_name(err));
        adxl345_cleanup_handles();
        return err;
    }

    uint8_t devid = 0;
    err = adxl345_read_regs(ADXL345_REG_DEVID, &devid, 1);
    if (err != ESP_OK || devid != ADXL345_EXPECTED_DEVID) {
        ESP_LOGE(TAG, "ADXL345 DEVID check failed: got 0x%02X (expected 0xE5), err=%s",
                 devid, esp_err_to_name(err));
        adxl345_cleanup_handles();
        return (err != ESP_OK) ? err : ESP_ERR_NOT_FOUND;
    }

    err = adxl345_write_reg(ADXL345_REG_DATA_FORMAT, ADXL345_FORMAT_FULLRES_16G);
    if (err == ESP_OK) {
        err = adxl345_write_reg(ADXL345_REG_BW_RATE, ADXL345_RATE_100HZ);
    }
    if (err == ESP_OK) {
        err = adxl345_write_reg(ADXL345_REG_POWER_CTL, ADXL345_MEASURE_MODE);
    }

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ADXL345 register configuration failed (%s)", esp_err_to_name(err));
        adxl345_cleanup_handles();
        return err;
    }

    s_initialized = true;
    ESP_LOGI(TAG, "ADXL345 SPI ready (host=%d, CS=GPIO%d, 100 Hz, Full-Res +-16g)",
             (int)s_host_id, (int)cfg->cs_io_num);
    return ESP_OK;
}

esp_err_t bb_adxl345_deinit(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    (void)adxl345_write_reg(ADXL345_REG_POWER_CTL, 0x00);
    adxl345_cleanup_handles();
    s_initialized = false;
    return ESP_OK;
}

esp_err_t bb_adxl345_read_sample(bb_adxl345_sample_t *out_sample)
{
    if (out_sample == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t raw[6] = {0};
    int64_t now_us = esp_timer_get_time();
    if (now_us < 0) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = adxl345_read_regs(ADXL345_REG_DATAX0, raw, sizeof(raw));
    if (err != ESP_OK) {
        return err;
    }

    /* Little-endian signed 16-bit decoding */
    int16_t raw_x = (int16_t)(((uint16_t)raw[1] << 8) | (uint16_t)raw[0]);
    int16_t raw_y = (int16_t)(((uint16_t)raw[3] << 8) | (uint16_t)raw[2]);
    int16_t raw_z = (int16_t)(((uint16_t)raw[5] << 8) | (uint16_t)raw[4]);

    /* FULL_RES = 256 LSB/g (1000 / 256 = 3.90625 mg/LSB) */
    out_sample->timestamp_us = now_us;
    out_sample->accel_x_mg = (int32_t)(((int64_t)raw_x * 1000) / 256);
    out_sample->accel_y_mg = (int32_t)(((int64_t)raw_y * 1000) / 256);
    out_sample->accel_z_mg = (int32_t)(((int64_t)raw_z * 1000) / 256);

    return ESP_OK;
}

esp_err_t bb_adxl345_self_test(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t devid = 0;
    esp_err_t err = adxl345_read_regs(ADXL345_REG_DEVID, &devid, 1);
    if (err != ESP_OK || devid != ADXL345_EXPECTED_DEVID) {
        return (err != ESP_OK) ? err : ESP_ERR_NOT_FOUND;
    }

    bb_adxl345_sample_t sample;
    return bb_adxl345_read_sample(&sample);
}
