#ifndef BLACKBOX_IMU_I2C_H
#define BLACKBOX_IMU_I2C_H

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BB_MPU6050_ACCEL_2G  = 0,
    BB_MPU6050_ACCEL_4G  = 1,
    BB_MPU6050_ACCEL_8G  = 2,
    BB_MPU6050_ACCEL_16G = 3,
} bb_mpu6050_accel_range_t;

typedef enum {
    BB_MPU6050_GYRO_250DPS  = 0,
    BB_MPU6050_GYRO_500DPS  = 1,
    BB_MPU6050_GYRO_1000DPS = 2,
    BB_MPU6050_GYRO_2000DPS = 3,
} bb_mpu6050_gyro_range_t;

/** MPU6050 I2C driver configuration (ESP-IDF i2c_master). */
typedef struct {
    i2c_port_num_t i2c_port;              /**< I2C_NUM_0 or I2C_NUM_1 */
    gpio_num_t sda_io_num;                /**< SDA pin (ignored when manage_i2c_bus is false) */
    gpio_num_t scl_io_num;                /**< SCL pin (ignored when manage_i2c_bus is false) */
    uint8_t dev_addr;                     /**< 0x68 (AD0 = GND) or 0x69 (AD0 = 3.3V) */
    uint32_t scl_speed_hz;                /**< I2C clock in Hz (10 kHz to 400 kHz) */
    bb_mpu6050_accel_range_t accel_range; /**< Accelerometer range (default +-8g) */
    bb_mpu6050_gyro_range_t gyro_range;   /**< Gyroscope range (default +-500 dps) */
    bool manage_i2c_bus;                  /**< true: create bus; false: use existing_bus */
    i2c_master_bus_handle_t existing_bus; /**< Bus handle when manage_i2c_bus is false */
} bb_mpu6050_config_t;

/** One 6-axis MPU6050 sample in fixed-point mg and mdps. */
typedef struct {
    int64_t timestamp_us; /**< Monotonic timestamp in microseconds */
    int32_t accel_x_mg;   /**< X acceleration in milli-g */
    int32_t accel_y_mg;   /**< Y acceleration in milli-g */
    int32_t accel_z_mg;   /**< Z acceleration in milli-g */
    int32_t gyro_x_mdps;  /**< X angular rate in milli-deg/s */
    int32_t gyro_y_mdps;  /**< Y angular rate in milli-deg/s */
    int32_t gyro_z_mdps;  /**< Z angular rate in milli-deg/s */
    int16_t temp_c_x100;  /**< Die temperature in 0.01 C units */
} bb_mpu6050_sample_t;

#define BB_MPU6050_CONFIG_DEFAULT() {          \
    .i2c_port = I2C_NUM_0,                     \
    .sda_io_num = GPIO_NUM_NC,                 \
    .scl_io_num = GPIO_NUM_NC,                 \
    .dev_addr = 0x68,                          \
    .scl_speed_hz = 400000,                    \
    .accel_range = BB_MPU6050_ACCEL_8G,        \
    .gyro_range = BB_MPU6050_GYRO_500DPS,      \
    .manage_i2c_bus = true,                    \
    .existing_bus = NULL                       \
}

/** Initialize the MPU6050 over I2C, reset defaults, and configure 100 Hz output. */
esp_err_t bb_mpu6050_init(const bb_mpu6050_config_t *cfg);

/** Put the MPU6050 into sleep mode and release owned I2C handles. */
esp_err_t bb_mpu6050_deinit(void);

/** Read one 14-byte burst sample and scale accel/gyro to mg and mdps. */
esp_err_t bb_mpu6050_read_sample(bb_mpu6050_sample_t *out_sample);

/** Verify WHO_AM_I (0x68 or 0x70..0x75) and read one test sample. */
esp_err_t bb_mpu6050_self_test(void);

#ifdef __cplusplus
}
#endif

#endif /* BLACKBOX_IMU_I2C_H */
