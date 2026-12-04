#include "blackbox_imu_i2c.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "bb_imu_i2c";

/* MPU6050 Register Map */
#define MPU6050_REG_SMPLRT_DIV      0x19
#define MPU6050_REG_CONFIG          0x1A
#define MPU6050_REG_GYRO_CONFIG     0x1B
#define MPU6050_REG_ACCEL_CONFIG    0x1C
#define MPU6050_REG_ACCEL_XOUT_H    0x3B
#define MPU6050_REG_PWR_MGMT_1      0x6B
#define MPU6050_REG_WHO_AM_I        0x75

#define MPU6050_EXPECTED_WHO_AM_I   0x68
#define MPU6050_I2C_TIMEOUT_MS      10
#define MPU6050_RESET_DELAY_MS      100
#define MPU6050_WAKEUP_DELAY_MS     35
#define MPU6050_SETTLE_DELAY_MS     10
#define MPU6050_MIN_SCL_HZ          10000U
#define MPU6050_MAX_SCL_HZ          400000U

static i2c_master_bus_handle_t s_bus_handle = NULL;
static i2c_master_dev_handle_t s_dev_handle = NULL;
static bool s_bus_owned = false;
static bool s_initialized = false;

static int32_t s_accel_lsb_per_g = 4096;   /* Default +-8g */
static int32_t s_gyro_lsb_per_10dps = 655; /* Default +-500 dps (65.5 LSB/dps) */

static bool is_supported_mpu_id(uint8_t who_am_i)
{
    /* 0x68 = original MPU-6050; 0x70..0x75 = compatible MPU-65xx / modern GY-521 dies */
    return (who_am_i == MPU6050_EXPECTED_WHO_AM_I) ||
           (who_am_i >= 0x70U && who_am_i <= 0x75U);
}

static esp_err_t mpu6050_write_reg(uint8_t reg, uint8_t value)
{
    uint8_t payload[2] = { reg, value };
    return i2c_master_transmit(s_dev_handle, payload, sizeof(payload), MPU6050_I2C_TIMEOUT_MS);
}

static esp_err_t mpu6050_read_regs(uint8_t start_reg, uint8_t *rx_data, size_t len)
{
    return i2c_master_transmit_receive(s_dev_handle, &start_reg, 1, rx_data, len, MPU6050_I2C_TIMEOUT_MS);
}

static void mpu6050_cleanup_handles(void)
{
    if (s_dev_handle != NULL) {
        (void)i2c_master_bus_rm_device(s_dev_handle);
        s_dev_handle = NULL;
    }
    if (s_bus_owned && s_bus_handle != NULL) {
        (void)i2c_del_master_bus(s_bus_handle);
        s_bus_owned = false;
    }
    s_bus_handle = NULL;
}

static int32_t accel_range_to_lsb(bb_mpu6050_accel_range_t range)
{
    switch (range) {
        case BB_MPU6050_ACCEL_2G:  return 16384;
        case BB_MPU6050_ACCEL_4G:  return 8192;
        case BB_MPU6050_ACCEL_8G:  return 4096;
        case BB_MPU6050_ACCEL_16G: return 2048;
        default:                   return 4096;
    }
}

static int32_t gyro_range_to_lsb_x10(bb_mpu6050_gyro_range_t range)
{
    switch (range) {
        case BB_MPU6050_GYRO_250DPS:  return 1310; /* 131.0 LSB/dps */
        case BB_MPU6050_GYRO_500DPS:  return 655;  /*  65.5 LSB/dps */
        case BB_MPU6050_GYRO_1000DPS: return 328;  /*  32.8 LSB/dps */
        case BB_MPU6050_GYRO_2000DPS: return 164;  /*  16.4 LSB/dps */
        default:                      return 655;
    }
}

esp_err_t bb_mpu6050_init(const bb_mpu6050_config_t *cfg)
{
    if (cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (cfg->dev_addr != 0x68 && cfg->dev_addr != 0x69) {
        ESP_LOGE(TAG, "Invalid MPU6050 I2C address: 0x%02X (expected 0x68 or 0x69)", cfg->dev_addr);
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->accel_range < BB_MPU6050_ACCEL_2G || cfg->accel_range > BB_MPU6050_ACCEL_16G ||
        cfg->gyro_range < BB_MPU6050_GYRO_250DPS || cfg->gyro_range > BB_MPU6050_GYRO_2000DPS) {
        ESP_LOGE(TAG, "Invalid MPU6050 accel/gyro range");
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t scl_hz = (cfg->scl_speed_hz > 0U) ? cfg->scl_speed_hz : MPU6050_MAX_SCL_HZ;
    if (scl_hz < MPU6050_MIN_SCL_HZ || scl_hz > MPU6050_MAX_SCL_HZ) {
        ESP_LOGE(TAG, "Invalid I2C SCL speed: %lu Hz (range 10..400 kHz)", (unsigned long)scl_hz);
        return ESP_ERR_INVALID_ARG;
    }

    s_bus_owned = false;

    if (cfg->manage_i2c_bus) {
        if (!GPIO_IS_VALID_OUTPUT_GPIO(cfg->sda_io_num) ||
            !GPIO_IS_VALID_OUTPUT_GPIO(cfg->scl_io_num) ||
            cfg->sda_io_num == cfg->scl_io_num) {
            ESP_LOGE(TAG, "Invalid or conflicting MPU6050 SDA/SCL pins (%d, %d)",
                     (int)cfg->sda_io_num, (int)cfg->scl_io_num);
            return ESP_ERR_INVALID_ARG;
        }

        i2c_master_bus_config_t bus_cfg;
        memset(&bus_cfg, 0, sizeof(bus_cfg));
        bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
        bus_cfg.i2c_port = cfg->i2c_port;
        bus_cfg.scl_io_num = cfg->scl_io_num;
        bus_cfg.sda_io_num = cfg->sda_io_num;
        bus_cfg.glitch_ignore_cnt = 7;
        bus_cfg.flags.enable_internal_pullup = true;

        esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus_handle);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "i2c_new_master_bus failed (%s)", esp_err_to_name(err));
            return err;
        }
        s_bus_owned = true;
    } else {
        if (cfg->existing_bus == NULL) {
            ESP_LOGE(TAG, "existing_bus is required when manage_i2c_bus = false");
            return ESP_ERR_INVALID_ARG;
        }
        s_bus_handle = cfg->existing_bus;
    }

    i2c_device_config_t dev_cfg;
    memset(&dev_cfg, 0, sizeof(dev_cfg));
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = cfg->dev_addr;
    dev_cfg.scl_speed_hz = scl_hz;

    esp_err_t err = i2c_master_bus_add_device(s_bus_handle, &dev_cfg, &s_dev_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c_master_bus_add_device failed (%s)", esp_err_to_name(err));
        mpu6050_cleanup_handles();
        return err;
    }

    /* Verify WHO_AM_I against MPU-6050 (0x68) and register-compatible GY-521 variants (0x70..0x75). */
    uint8_t who_am_i = 0;
    err = mpu6050_read_regs(MPU6050_REG_WHO_AM_I, &who_am_i, 1);
    if (err != ESP_OK || !is_supported_mpu_id(who_am_i)) {
        if (err == ESP_OK) {
            uint8_t pwr_mgmt_1 = 0;
            esp_err_t pwr_err = mpu6050_read_regs(MPU6050_REG_PWR_MGMT_1, &pwr_mgmt_1, 1);
            ESP_LOGE(TAG,
                     "MPU6050 WHO_AM_I check failed at 0x%02X: got 0x%02X (expected 0x68 or 0x70..0x75), "
                     "PWR_MGMT_1(0x6B)=0x%02X (%s)",
                     cfg->dev_addr, who_am_i, pwr_mgmt_1, esp_err_to_name(pwr_err));
        } else {
            ESP_LOGE(TAG, "MPU6050 WHO_AM_I read failed at 0x%02X: err=%s",
                     cfg->dev_addr, esp_err_to_name(err));
        }
        mpu6050_cleanup_handles();
        return (err != ESP_OK) ? err : ESP_ERR_NOT_FOUND;
    }
    if (who_am_i != MPU6050_EXPECTED_WHO_AM_I) {
        ESP_LOGW(TAG, "GY-521 compatible variant detected at 0x%02X (WHO_AM_I=0x%02X)",
                 cfg->dev_addr, who_am_i);
    }

    /* Reset device to known defaults across MCU soft resets, then wake on X-gyro PLL. */
    err = mpu6050_write_reg(MPU6050_REG_PWR_MGMT_1, 0x80);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(MPU6050_RESET_DELAY_MS));
        err = mpu6050_write_reg(MPU6050_REG_PWR_MGMT_1, 0x01);
    }
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(MPU6050_WAKEUP_DELAY_MS));
        /* DLPF_CFG = 3 (~44 Hz bandwidth, 1 kHz internal gyro rate) */
        err = mpu6050_write_reg(MPU6050_REG_CONFIG, 0x03);
    }
    if (err == ESP_OK) {
        /* Sample Rate = 1000 Hz / (1 + 9) = 100 Hz */
        err = mpu6050_write_reg(MPU6050_REG_SMPLRT_DIV, 9);
    }
    if (err == ESP_OK) {
        uint8_t gyro_cfg_reg = (uint8_t)(((uint8_t)cfg->gyro_range & 0x03U) << 3);
        err = mpu6050_write_reg(MPU6050_REG_GYRO_CONFIG, gyro_cfg_reg);
    }
    if (err == ESP_OK) {
        uint8_t accel_cfg_reg = (uint8_t)(((uint8_t)cfg->accel_range & 0x03U) << 3);
        err = mpu6050_write_reg(MPU6050_REG_ACCEL_CONFIG, accel_cfg_reg);
    }

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MPU6050 register configuration failed (%s)", esp_err_to_name(err));
        mpu6050_cleanup_handles();
        return err;
    }

    vTaskDelay(pdMS_TO_TICKS(MPU6050_SETTLE_DELAY_MS));

    s_accel_lsb_per_g = accel_range_to_lsb(cfg->accel_range);
    s_gyro_lsb_per_10dps = gyro_range_to_lsb_x10(cfg->gyro_range);
    s_initialized = true;

    ESP_LOGI(TAG, "MPU6050 I2C ready (addr=0x%02X, 100 Hz, WHO_AM_I=0x%02X, timeout=%d ms)",
             cfg->dev_addr, who_am_i, MPU6050_I2C_TIMEOUT_MS);
    return ESP_OK;
}

esp_err_t bb_mpu6050_deinit(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    (void)mpu6050_write_reg(MPU6050_REG_PWR_MGMT_1, 0x40);
    mpu6050_cleanup_handles();
    s_initialized = false;
    return ESP_OK;
}

esp_err_t bb_mpu6050_read_sample(bb_mpu6050_sample_t *out_sample)
{
    if (out_sample == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    /* 14-byte burst read: ACCEL(6) + TEMP(2) + GYRO(6) */
    uint8_t raw[14] = {0};
    int64_t now_us = esp_timer_get_time();
    if (now_us < 0) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = mpu6050_read_regs(MPU6050_REG_ACCEL_XOUT_H, raw, sizeof(raw));
    if (err != ESP_OK) {
        return err;
    }

    /* Big-endian signed 16-bit decoding */
    int16_t raw_ax   = (int16_t)(((uint16_t)raw[0]  << 8) | (uint16_t)raw[1]);
    int16_t raw_ay   = (int16_t)(((uint16_t)raw[2]  << 8) | (uint16_t)raw[3]);
    int16_t raw_az   = (int16_t)(((uint16_t)raw[4]  << 8) | (uint16_t)raw[5]);
    int16_t raw_temp = (int16_t)(((uint16_t)raw[6]  << 8) | (uint16_t)raw[7]);
    int16_t raw_gx   = (int16_t)(((uint16_t)raw[8]  << 8) | (uint16_t)raw[9]);
    int16_t raw_gy   = (int16_t)(((uint16_t)raw[10] << 8) | (uint16_t)raw[11]);
    int16_t raw_gz   = (int16_t)(((uint16_t)raw[12] << 8) | (uint16_t)raw[13]);

    out_sample->timestamp_us = now_us;
    out_sample->accel_x_mg   = (int32_t)(((int64_t)raw_ax * 1000) / s_accel_lsb_per_g);
    out_sample->accel_y_mg   = (int32_t)(((int64_t)raw_ay * 1000) / s_accel_lsb_per_g);
    out_sample->accel_z_mg   = (int32_t)(((int64_t)raw_az * 1000) / s_accel_lsb_per_g);
    out_sample->gyro_x_mdps  = (int32_t)(((int64_t)raw_gx * 10000) / s_gyro_lsb_per_10dps);
    out_sample->gyro_y_mdps  = (int32_t)(((int64_t)raw_gy * 10000) / s_gyro_lsb_per_10dps);
    out_sample->gyro_z_mdps  = (int32_t)(((int64_t)raw_gz * 10000) / s_gyro_lsb_per_10dps);
    out_sample->temp_c_x100  = (int16_t)(((int32_t)raw_temp * 100) / 340 + 3653);

    return ESP_OK;
}

esp_err_t bb_mpu6050_self_test(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t who_am_i = 0;
    esp_err_t err = mpu6050_read_regs(MPU6050_REG_WHO_AM_I, &who_am_i, 1);
    if (err != ESP_OK || !is_supported_mpu_id(who_am_i)) {
        return (err != ESP_OK) ? err : ESP_ERR_NOT_FOUND;
    }

    bb_mpu6050_sample_t sample;
    return bb_mpu6050_read_sample(&sample);
}
