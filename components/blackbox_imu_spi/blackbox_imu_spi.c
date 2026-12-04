#include "blackbox_imu_spi.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "bb_imu_spi";

/* Bosch BMI160 Register Map (datasheet / BMI160_SensorAPI bmi160_defs.h) */
#define BMI160_REG_CHIP_ID          0x00U
#define BMI160_REG_PMU_STATUS       0x03U
#define BMI160_REG_ACC_DATA_X_LSB   0x12U
#define BMI160_REG_ACC_CONF         0x40U
#define BMI160_REG_ACC_RANGE        0x41U
#define BMI160_REG_CMD              0x7EU
#define BMI160_REG_SPI_COMM_TEST    0x7FU

/* SPI Framing Bits (7-bit address, MSB=1 for read, auto-increment burst, 0 dummy bytes) */
#define BMI160_SPI_READ_BIT         0x80U
#define BMI160_SPI_ADDR_MASK        0x7FU

/* Register Values & Masks */
#define BMI160_EXPECTED_CHIP_ID     0xD1U
#define BMI160_PMU_ACC_MASK         0x30U
#define BMI160_PMU_ACC_NORMAL       0x10U
#define BMI160_ACC_CONF_100HZ_NORM  0x28U /* acc_us=0, acc_bwp=0x02 (Normal/OSR1), acc_odr=0x08 (100 Hz) */
#define BMI160_ACC_RANGE_16G        0x0CU /* +-16g (2048 LSB/g) */
#define BMI160_CMD_ACC_SUSPEND      0x10U
#define BMI160_CMD_ACC_NORMAL       0x11U
#define BMI160_CMD_SOFT_RESET       0xB6U

/* Timing Constraints (datasheet: t_idle_suspend >= 450 us, accel wake <= 3.8 ms + 10 ms 100 Hz ODR) */
#define BMI160_SUSPEND_DELAY_MS     2U
/* Wait 15 ms (3.8 ms wake + one 100 Hz conversion) so sample 0 is valid. */
#define BMI160_ACCEL_WAKE_DELAY_MS  15U
#define BMI160_SOFT_RESET_DELAY_MS  15U

#define BMI160_MIN_CLK_HZ           100000
#define BMI160_MAX_CLK_HZ           10000000
#define BMI160_MAX_BURST_BYTES      16U

/* Static DMA-capable internal SRAM transfer buffers (never pass stack buffers to DMA SPI). */
DMA_ATTR static uint8_t s_tx_buf[20];
DMA_ATTR static uint8_t s_rx_buf[20];

static spi_device_handle_t s_spi_dev = NULL;
static spi_host_device_t s_host_id = SPI3_HOST;
static bool s_bus_owned = false;
static bool s_initialized = false;

static void bmi160_delay_ms(uint32_t ms)
{
    /* Add 1 tick so FreeRTOS partial-tick phase never under-sleeps below ms. */
    vTaskDelay(pdMS_TO_TICKS(ms) + 1U);
}

static esp_err_t bmi160_write_reg(uint8_t reg, uint8_t value)
{
    s_tx_buf[0] = (uint8_t)(reg & BMI160_SPI_ADDR_MASK);
    s_tx_buf[1] = value;

    spi_transaction_t trans;
    memset(&trans, 0, sizeof(trans));
    trans.length = 16;
    trans.tx_buffer = s_tx_buf;

    return spi_device_polling_transmit(s_spi_dev, &trans);
}

static esp_err_t bmi160_read_regs(uint8_t start_reg, uint8_t *rx_data, size_t len)
{
    if (len == 0U || len > BMI160_MAX_BURST_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(s_tx_buf, 0, len + 1U);
    memset(s_rx_buf, 0, len + 1U);

    s_tx_buf[0] = (uint8_t)((start_reg & BMI160_SPI_ADDR_MASK) | BMI160_SPI_READ_BIT);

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

static esp_err_t bmi160_switch_to_spi_mode(void)
{
    /*
     * BMI160 boots (and soft-resets) in I2C mode. Reading reg 0x7F produces the
     * CSB rising edge required to latch the internal interface into SPI mode.
     */
    uint8_t dummy = 0;
    esp_err_t err = bmi160_read_regs(BMI160_REG_SPI_COMM_TEST, &dummy, 1U);
    if (err == ESP_OK) {
        bmi160_delay_ms(BMI160_SUSPEND_DELAY_MS);
    }
    return err;
}

static void bmi160_cleanup_handles(void)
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

esp_err_t bb_bmi160_init(const bb_bmi160_config_t *cfg)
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
        ESP_LOGE(TAG, "Invalid BMI160 CSB pin: %d", (int)cfg->cs_io_num);
        return ESP_ERR_INVALID_ARG;
    }

    int clk_hz = (cfg->clock_speed_hz > 0) ? cfg->clock_speed_hz : 2000000;
    if (clk_hz < BMI160_MIN_CLK_HZ || clk_hz > BMI160_MAX_CLK_HZ) {
        ESP_LOGE(TAG, "Invalid BMI160 SPI clock: %d Hz (range 100 kHz .. 10 MHz)", clk_hz);
        return ESP_ERR_INVALID_ARG;
    }

    s_host_id = cfg->host_id;
    s_bus_owned = false;

    if (cfg->manage_spi_bus) {
        if (!GPIO_IS_VALID_OUTPUT_GPIO(cfg->mosi_io_num) ||
            !GPIO_IS_VALID_GPIO(cfg->miso_io_num) ||
            !GPIO_IS_VALID_OUTPUT_GPIO(cfg->sclk_io_num)) {
            ESP_LOGE(TAG, "Invalid BMI160 MOSI/MISO/SCLK pins");
            return ESP_ERR_INVALID_ARG;
        }
        if (cfg->mosi_io_num == cfg->miso_io_num ||
            cfg->mosi_io_num == cfg->sclk_io_num ||
            cfg->mosi_io_num == cfg->cs_io_num ||
            cfg->miso_io_num == cfg->sclk_io_num ||
            cfg->miso_io_num == cfg->cs_io_num ||
            cfg->sclk_io_num == cfg->cs_io_num) {
            ESP_LOGE(TAG, "Duplicate GPIO assignment in BMI160 SPI config");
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
    dev_cfg.mode = 0; /* BMI160 supports SPI Mode 0 (CPOL=0, CPHA=0) and Mode 3 */
    dev_cfg.spics_io_num = cfg->cs_io_num;
    dev_cfg.queue_size = 1;

    esp_err_t err = spi_bus_add_device(s_host_id, &dev_cfg, &s_spi_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_add_device failed (%s)", esp_err_to_name(err));
        bmi160_cleanup_handles();
        return err;
    }

    /* 1. Switch interface to SPI and verify CHIP_ID before reset. */
    uint8_t chip_id = 0;
    err = bmi160_switch_to_spi_mode();
    if (err == ESP_OK) {
        err = bmi160_read_regs(BMI160_REG_CHIP_ID, &chip_id, 1U);
    }
    if (err != ESP_OK || chip_id != BMI160_EXPECTED_CHIP_ID) {
        ESP_LOGE(TAG, "BMI160 CHIP_ID check failed: got 0x%02X (expected 0xD1), err=%s",
                 chip_id, esp_err_to_name(err));
        bmi160_cleanup_handles();
        return (err != ESP_OK) ? err : ESP_ERR_NOT_FOUND;
    }

    /* 2. Soft-reset into known defaults, then re-latch SPI mode (reset returns chip to I2C). */
    err = bmi160_write_reg(BMI160_REG_CMD, BMI160_CMD_SOFT_RESET);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "BMI160 soft reset failed (%s)", esp_err_to_name(err));
        bmi160_cleanup_handles();
        return err;
    }
    bmi160_delay_ms(BMI160_SOFT_RESET_DELAY_MS);

    chip_id = 0;
    err = bmi160_switch_to_spi_mode();
    if (err == ESP_OK) {
        err = bmi160_read_regs(BMI160_REG_CHIP_ID, &chip_id, 1U);
    }
    if (err != ESP_OK || chip_id != BMI160_EXPECTED_CHIP_ID) {
        ESP_LOGE(TAG, "BMI160 post-reset CHIP_ID check failed: got 0x%02X, err=%s",
                 chip_id, esp_err_to_name(err));
        bmi160_cleanup_handles();
        return (err != ESP_OK) ? err : ESP_ERR_NOT_FOUND;
    }

    /* 3. Configure accelerometer while respecting suspend-mode inter-write t_idle (>= 450 us). */
    err = bmi160_write_reg(BMI160_REG_ACC_CONF, BMI160_ACC_CONF_100HZ_NORM);
    if (err == ESP_OK) {
        bmi160_delay_ms(BMI160_SUSPEND_DELAY_MS);
        err = bmi160_write_reg(BMI160_REG_ACC_RANGE, BMI160_ACC_RANGE_16G);
    }
    if (err == ESP_OK) {
        bmi160_delay_ms(BMI160_SUSPEND_DELAY_MS);
        err = bmi160_write_reg(BMI160_REG_CMD, BMI160_CMD_ACC_NORMAL);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "BMI160 register configuration failed (%s)", esp_err_to_name(err));
        bmi160_cleanup_handles();
        return err;
    }

    /* 4. Wait for accelerometer wake-up and verify PMU_STATUS reports Normal mode. */
    bmi160_delay_ms(BMI160_ACCEL_WAKE_DELAY_MS);
    uint8_t pmu_status = 0;
    err = bmi160_read_regs(BMI160_REG_PMU_STATUS, &pmu_status, 1U);
    if (err != ESP_OK || (pmu_status & BMI160_PMU_ACC_MASK) != BMI160_PMU_ACC_NORMAL) {
        ESP_LOGE(TAG, "BMI160 failed to enter Accel Normal mode: PMU_STATUS=0x%02X, err=%s",
                 pmu_status, esp_err_to_name(err));
        bmi160_cleanup_handles();
        return (err != ESP_OK) ? err : ESP_ERR_INVALID_RESPONSE;
    }

    s_initialized = true;
    ESP_LOGI(TAG, "BMI160 SPI ready (host=%d, CSB=GPIO%d, Mode 0, 100 Hz, +-16g)",
             (int)s_host_id, (int)cfg->cs_io_num);
    return ESP_OK;
}

esp_err_t bb_bmi160_deinit(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    (void)bmi160_write_reg(BMI160_REG_CMD, BMI160_CMD_ACC_SUSPEND);
    bmi160_cleanup_handles();
    s_initialized = false;
    return ESP_OK;
}

esp_err_t bb_bmi160_read_sample(bb_bmi160_sample_t *out_sample)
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

    esp_err_t err = bmi160_read_regs(BMI160_REG_ACC_DATA_X_LSB, raw, sizeof(raw));
    if (err != ESP_OK) {
        return err;
    }

    /* Little-endian signed 16-bit decoding (X_LSB..Z_MSB) */
    int16_t raw_x = (int16_t)(((uint16_t)raw[1] << 8) | (uint16_t)raw[0]);
    int16_t raw_y = (int16_t)(((uint16_t)raw[3] << 8) | (uint16_t)raw[2]);
    int16_t raw_z = (int16_t)(((uint16_t)raw[5] << 8) | (uint16_t)raw[4]);

    /* +-16g range = 2048 LSB/g (1000 / 2048 = 0.48828125 mg/LSB) */
    out_sample->timestamp_us = now_us;
    out_sample->accel_x_mg = (int32_t)(((int64_t)raw_x * 1000) / 2048);
    out_sample->accel_y_mg = (int32_t)(((int64_t)raw_y * 1000) / 2048);
    out_sample->accel_z_mg = (int32_t)(((int64_t)raw_z * 1000) / 2048);

    return ESP_OK;
}

esp_err_t bb_bmi160_self_test(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t chip_id = 0;
    esp_err_t err = bmi160_read_regs(BMI160_REG_CHIP_ID, &chip_id, 1U);
    if (err != ESP_OK || chip_id != BMI160_EXPECTED_CHIP_ID) {
        return (err != ESP_OK) ? err : ESP_ERR_NOT_FOUND;
    }

    uint8_t pmu_status = 0;
    err = bmi160_read_regs(BMI160_REG_PMU_STATUS, &pmu_status, 1U);
    if (err != ESP_OK || (pmu_status & BMI160_PMU_ACC_MASK) != BMI160_PMU_ACC_NORMAL) {
        return (err != ESP_OK) ? err : ESP_ERR_INVALID_RESPONSE;
    }

    bb_bmi160_sample_t sample;
    return bb_bmi160_read_sample(&sample);
}
