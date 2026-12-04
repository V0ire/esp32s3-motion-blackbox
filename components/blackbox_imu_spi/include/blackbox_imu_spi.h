#ifndef BLACKBOX_IMU_SPI_H
#define BLACKBOX_IMU_SPI_H

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** BMI160 SPI driver configuration (ESP-IDF spi_master, Mode 0). */
typedef struct {
    spi_host_device_t host_id; /**< SPI2_HOST or SPI3_HOST (use SPI3_HOST isolated from microSD) */
    gpio_num_t mosi_io_num;    /**< MOSI / SDI pin (ignored when manage_spi_bus is false) */
    gpio_num_t miso_io_num;    /**< MISO / SDO pin (ignored when manage_spi_bus is false) */
    gpio_num_t sclk_io_num;    /**< SCLK pin (ignored when manage_spi_bus is false) */
    gpio_num_t cs_io_num;      /**< Chip Select (CSB) pin (required) */
    int clock_speed_hz;        /**< SPI clock in Hz (100 kHz to 10 MHz; default 2 MHz) */
    bool manage_spi_bus;       /**< true: initialize SPI bus; false: use initialized bus */
} bb_bmi160_config_t;

/** One 3-axis BMI160 acceleration sample in fixed-point milli-g. */
typedef struct {
    int64_t timestamp_us; /**< Monotonic timestamp in microseconds */
    int32_t accel_x_mg;   /**< X acceleration in milli-g */
    int32_t accel_y_mg;   /**< Y acceleration in milli-g */
    int32_t accel_z_mg;   /**< Z acceleration in milli-g */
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

/** Initialize the BMI160 over SPI Mode 0, soft-reset, and enable 100 Hz +-16g mode. */
esp_err_t bb_bmi160_init(const bb_bmi160_config_t *cfg);

/** Suspend the BMI160 accelerometer and release owned SPI handles. */
esp_err_t bb_bmi160_deinit(void);

/** Read one 6-byte acceleration burst using static DMA buffers and scale to mg. */
esp_err_t bb_bmi160_read_sample(bb_bmi160_sample_t *out_sample);

/** Verify CHIP_ID (0xD1), Normal PMU state, and read one test sample. */
esp_err_t bb_bmi160_self_test(void);

#ifdef __cplusplus
}
#endif

#endif /* BLACKBOX_IMU_SPI_H */
