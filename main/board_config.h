#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_common.h"

/*
 * =========================================================================
 * Physical Hardware Pinout — ESP32-S3-DevKitC-1 (UNVERIFIED ON HW)
 * =========================================================================
 * Hardware BOM:
 *   1. ESP32-S3-DevKitC-1
 *   2. HW-203 16-pin SD Card (+3.3 -> 3V3 direct, 3.3V SPI logic) on SPI2_HOST
 *   3. BMI160 4-wire SPI (strict 3.3V) on SPI3_HOST
 *   4. GY-521 MPU-6050 (3.3V, AD0 -> GND, addr 0x68) on I2C_NUM_0
 *   5. OLED 0.91" 128x32 SSD1306 (3.3V, addr 0x3C) on I2C_NUM_1
 *   - External LED: none (BB_LED_PIN = GPIO_NUM_NC)
 *
 * Avoided ESP32-S3 pins:
 *   0, 3, 45, 46 : boot/strapping
 *   19, 20       : native USB-JTAG/Serial
 *   22..25       : unavailable on standard ESP32-S3 packages
 *   26..32       : internal SPI Flash
 *   33..37       : internal Octal PSRAM (N8R8 / N16R8)
 *   38, 48       : onboard WS2812 RGB LED (DevKitC-1 v1.1 / v1.0)
 *   39..42       : JTAG
 *   43, 44       : UART0 TX/RX (USB-UART monitor/flash)
 */

/* HW-203 microSD Card — SPI2_HOST (native FSPI IOMUX pins, isolated from BMI160) */
#define BB_SD_SPI_HOST          SPI2_HOST
#define BB_SD_PIN_MOSI          GPIO_NUM_11  /* J1-17 (SD_MOSI) */
#define BB_SD_PIN_MISO          GPIO_NUM_13  /* J1-19 (SD_MISO) */
#define BB_SD_PIN_SCLK          GPIO_NUM_12  /* J1-18 (SD_SCK)  */
#define BB_SD_PIN_CS            GPIO_NUM_10  /* J1-16 (SD_CS)   */
#define BB_SD_MAX_FREQ_KHZ      4000         /* Breadboard-safe 4 MHz (raise to 10000 on PCB) */
#define BB_SD_MAX_OPEN_FILES    4

/* BMI160 IMU — SPI3_HOST (Mode 0, isolated from microSD) */
#define BB_BMI160_SPI_HOST      SPI3_HOST
#define BB_BMI160_PIN_MOSI      GPIO_NUM_5   /* J1-5 (BMI_MOSI / SDA / SDI) */
#define BB_BMI160_PIN_MISO      GPIO_NUM_7   /* J1-7 (BMI_MISO / SDO / SA0) */
#define BB_BMI160_PIN_SCLK      GPIO_NUM_6   /* J1-6 (BMI_SCK  / SCL / SCK) */
#define BB_BMI160_PIN_CS        GPIO_NUM_4   /* J1-4 (BMI_CS   / CSB)       */
#define BB_BMI160_CLK_HZ        2000000

/* GY-521 MPU-6050 IMU — I2C_NUM_0 (100 kHz breadboard-safe, addr 0x68, AD0 -> GND) */
#define BB_MPU_I2C_PORT         I2C_NUM_0
#define BB_MPU_PIN_SDA          GPIO_NUM_17  /* J1-10 (MPU_SDA) */
#define BB_MPU_PIN_SCL          GPIO_NUM_18  /* J1-11 (MPU_SCL) */
#define BB_MPU_I2C_ADDR         0x68
#define BB_MPU_SCL_HZ           100000

/* External Status LED — disabled (no external LED in final BOM) */
#define BB_LED_PIN              GPIO_NUM_NC

/* OLED 0.91" 128x32 SSD1306 — I2C_NUM_1 (isolated from 100 Hz MPU6050 on I2C_NUM_0).
 * Keep BB_ENABLE_OLED = 0 until 128x32 SSD1306 driver is enabled in blackbox_interface. */
#define BB_ENABLE_OLED          0
#define BB_OLED_I2C_PORT        I2C_NUM_1
#define BB_OLED_PIN_SDA         GPIO_NUM_1   /* J3-4 (OLED_SDA) */
#define BB_OLED_PIN_SCL         GPIO_NUM_2   /* J3-5 (OLED_SCL) */
#define BB_OLED_I2C_ADDR        0x3C
#define BB_OLED_WIDTH           128
#define BB_OLED_HEIGHT          32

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
