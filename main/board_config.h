#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_common.h"

/*
 * =========================================================================
 * Physical Hardware Pinout (ALL PINS TBD / UNVERIFIED ON HARDWARE)
 * =========================================================================
 * Replace GPIO_NUM_NC ONLY after verifying the physical ESP32-S3 board
 * schematic, Flash/PSRAM variant, and strict 3.3V logic on every module.
 *
 * Forbidden ESP32-S3 pins:
 *   0, 3, 45, 46 : boot/strapping
 *   19, 20       : native USB-JTAG/Serial
 *   22..25       : unavailable on standard ESP32-S3 packages
 *   26..32       : internal SPI Flash
 *   33..37       : internal Octal PSRAM (if N16R8 / Octal variant)
 */

/* microSD Card — SPI2_HOST (isolated from ADXL345) */
#define BB_SD_SPI_HOST          SPI2_HOST
#define BB_SD_PIN_MOSI          GPIO_NUM_NC  /* TBD */
#define BB_SD_PIN_MISO          GPIO_NUM_NC  /* TBD */
#define BB_SD_PIN_SCLK          GPIO_NUM_NC  /* TBD */
#define BB_SD_PIN_CS            GPIO_NUM_NC  /* TBD */
#define BB_SD_MAX_FREQ_KHZ      10000        /* Conservative 10 MHz for breadboard */
#define BB_SD_MAX_OPEN_FILES    4

/* ADXL345 Accelerometer — SPI3_HOST (Mode 3, isolated from microSD) */
#define BB_ADXL_SPI_HOST        SPI3_HOST
#define BB_ADXL_PIN_MOSI        GPIO_NUM_NC  /* TBD */
#define BB_ADXL_PIN_MISO        GPIO_NUM_NC  /* TBD */
#define BB_ADXL_PIN_SCLK        GPIO_NUM_NC  /* TBD */
#define BB_ADXL_PIN_CS          GPIO_NUM_NC  /* TBD */
#define BB_ADXL_CLK_HZ          2000000

/* MPU6050 IMU — I2C_NUM_0 (400 kHz, addr 0x68) */
#define BB_MPU_I2C_PORT         I2C_NUM_0
#define BB_MPU_PIN_SDA          GPIO_NUM_NC  /* TBD */
#define BB_MPU_PIN_SCL          GPIO_NUM_NC  /* TBD */
#define BB_MPU_I2C_ADDR         0x68
#define BB_MPU_SCL_HZ           400000

/* Local Status LED (optional external 3.3V LED + resistor) */
#define BB_LED_PIN              GPIO_NUM_NC  /* TBD */

/* Optional SSD1306 OLED — gated OFF until physical module is confirmed.
 * Prefer I2C_NUM_1 to avoid bus contention with 100 Hz MPU6050 on I2C_NUM_0. */
#define BB_ENABLE_OLED          0
#define BB_OLED_I2C_PORT        I2C_NUM_1
#define BB_OLED_PIN_SDA         GPIO_NUM_NC  /* TBD */
#define BB_OLED_PIN_SCL         GPIO_NUM_NC  /* TBD */
#define BB_OLED_I2C_ADDR        0x3C

/* =========================================================================
 * Capture Policy & Static Memory Budgets (2s pre + 2s post MVP default)
 * ========================================================================= */
#define BB_SAMPLE_RATE_HZ       100U
#define BB_CAPTURE_PERIOD_MS    10U          /* 100 Hz */
#define BB_PRE_COUNT            400U         /* ~2.0 s across 2 sensors (200 rec/s) */
#define BB_POST_COUNT           400U         /* ~2.0 s across 2 sensors (200 rec/s) */
#define BB_EVENT_CAPACITY       (BB_PRE_COUNT + 1U + BB_POST_COUNT)

#define BB_TRIG_HIGH_MG         2000         /* 2.0 g magnitude threshold */
#define BB_TRIG_LOW_MG          1200         /* 1.2 g hysteresis rearm */
#define BB_TRIG_STREAK          3U           /* 3 consecutive samples */
#define BB_MAX_POST_US          3000000ULL   /* 3.0 s post-capture safety deadline */

/* =========================================================================
 * FreeRTOS Dual-Core Task Budgets
 * ========================================================================= */
#define BB_CAPTURE_TASK_CORE    1
#define BB_CAPTURE_TASK_PRIO    10
#define BB_CAPTURE_TASK_STACK   4096

#define BB_WRITER_TASK_CORE     0
#define BB_WRITER_TASK_PRIO     6
#define BB_WRITER_TASK_STACK    8192

#endif /* BOARD_CONFIG_H */
