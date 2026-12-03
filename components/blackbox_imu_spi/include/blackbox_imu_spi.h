#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief BMI160 SPI driver configuration (ESP-IDF v5.4+ spi_master).
 */
typedef struct {
    spi_host_device_t host_id; /**< SPI2_HOST or SPI3_HOST (prefer SPI3_HOST isolated from SD) */
    gpio_num_t mosi_io_num;    /**< MOSI / SDA / SDI pin (ignored if manage_spi_bus = false) */
    gpio_num_t miso_io_num;    /**< MISO / SDO / SA0 pin (ignored if manage_spi_bus = false) */
    gpio_num_t sclk_io_num;    /**< SCLK / SCL pin (ignored if manage_spi_bus = false) */
    gpio_num_t cs_io_num;      /**< BMI160 Chip Select (CSB) pin (required) */
    int clock_speed_hz;        /**< SPI clock in Hz (100 kHz .. 10 MHz; default 2 MHz) */
    bool manage_spi_bus;       /**< true = driver owns bus; false = shared externally initialized bus */
} bb_bmi160_config_t;

/**
 * @brief Single 3-axis BMI160 accelerometer sample in fixed-point milli-g (mg).
 */
typedef struct {
    int64_t timestamp_us; /**< Monotonic timestamp from esp_timer_get_time() */
    int32_t accel_x_mg;   /**< X acceleration (milli-g) */
    int32_t accel_y_mg;   /**< Y acceleration (milli-g) */
    int32_t accel_z_mg;   /**< Z acceleration (milli-g) */
} bb_bmi160_sample_t;

#define BB_BMI160_CONFIG_DEFAULT() { \
    .host_id = SPI3_HOST,            \
    .mosi_io_num = GPIO_NUM_NC,      \
    .miso_io_num = GPIO_NUM_NC,      \
    .sclk_io_num = GPIO_NUM_NC,      \
    .cs_io_num = GPIO_NUM_NC,        \
    .clock_speed_hz = 2000000,       \
    .manage_spi_bus = true           \
}

esp_err_t bb_bmi160_init(const bb_bmi160_config_t *cfg);
esp_err_t bb_bmi160_deinit(void);
esp_err_t bb_bmi160_read_sample(bb_bmi160_sample_t *out_sample);
esp_err_t bb_bmi160_self_test(void);

#ifdef __cplusplus
}
#endif
