#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_common.h"

/*
 * Hardware-Verified Pinout — ESP32-S3-WROOM-1-N16R8 (16 MB Flash, 8 MB Octal PSRAM)
 *   1. v474 microSD module (VCC = 5V, 3.3V SPI logic) on SPI2_HOST
 *   2. BMI160 4-wire SPI IMU (3.3V) on SPI3_HOST
 *   3. GY-521 MPU6050 IMU (3.3V, AD0 = GND, addr 0x68) on I2C_NUM_0
 *   4. SSD1306 0.91" 128x32 OLED (3.3V, addr 0x3C) on I2C_NUM_1
 *
 * Reserved ESP32-S3 pins (not used):
 *   0, 3, 45, 46 (strapping), 19..20 (USB-JTAG), 22..25 (unavailable),
 *   26..32 (Flash), 33..37 (Octal PSRAM), 38/48 (RGB LED), 39..42 (JTAG), 43..44 (UART0).
 */

/* v474 microSD card on SPI2_HOST (FSPI IOMUX pins, isolated from BMI160) */
#define BB_SD_SPI_HOST          SPI2_HOST
#define BB_SD_PIN_MOSI          GPIO_NUM_11
#define BB_SD_PIN_MISO          GPIO_NUM_13
#define BB_SD_PIN_SCLK          GPIO_NUM_12
#define BB_SD_PIN_CS            GPIO_NUM_10
#define BB_SD_MAX_FREQ_KHZ      4000         /* 4 MHz breadboard-safe clock */
#define BB_SD_MAX_OPEN_FILES    4

/* BMI160 IMU on SPI3_HOST (Mode 0, isolated from microSD) */
#define BB_BMI160_SPI_HOST      SPI3_HOST
#define BB_BMI160_PIN_MOSI      GPIO_NUM_5
#define BB_BMI160_PIN_MISO      GPIO_NUM_7
#define BB_BMI160_PIN_SCLK      GPIO_NUM_6
#define BB_BMI160_PIN_CS        GPIO_NUM_4
#define BB_BMI160_CLK_HZ        2000000

/* GY-521 MPU6050 IMU on I2C_NUM_0 (100 kHz, addr 0x68) */
#define BB_MPU_I2C_PORT         I2C_NUM_0
#define BB_MPU_PIN_SDA          GPIO_NUM_17
#define BB_MPU_PIN_SCL          GPIO_NUM_18
#define BB_MPU_I2C_ADDR         0x68
#define BB_MPU_SCL_HZ           100000

/* SSD1306 128x32 OLED on I2C_NUM_1 (isolated from 100 Hz MPU6050) */
#define BB_ENABLE_OLED          1
#define BB_OLED_I2C_PORT        I2C_NUM_1
#define BB_OLED_PIN_SDA         GPIO_NUM_1
#define BB_OLED_PIN_SCL         GPIO_NUM_2
#define BB_OLED_I2C_ADDR        0x3C

/* Boot delay so USB-Serial/JTAG (/dev/ttyACM0) connects before startup logs */
#define BB_BOOT_LOG_DELAY_MS    5000U

/* Capture policy and static window counts (5s pre + 5s post in Octal PSRAM) */
#define BB_SAMPLE_RATE_HZ       100U
#define BB_PRE_COUNT            1000U        /* 5.0 s at 200 rec/s (halved to 500 for 1 IMU) */
#define BB_POST_COUNT           1000U        /* 5.0 s at 200 rec/s (halved to 500 for 1 IMU) */
#define BB_EVENT_CAPACITY       (BB_PRE_COUNT + 1U + BB_POST_COUNT)

#define BB_TRIG_HIGH_MG         2000         /* 2.0 g shock threshold */
#define BB_TRIG_LOW_MG          1200         /* 1.2 g rearm threshold */
#define BB_TRIG_STREAK          3U           /* 3 consecutive samples >= high_mg */
#define BB_MAX_POST_US          6500000ULL   /* 6.5 s post-capture deadline */

/* FreeRTOS dual-core task schedule (Core 1: acquisition/FSM; Core 0: storage/HTTP/OLED) */
#define BB_SAMPLE_QUEUE_DEPTH   32U

#define BB_CORE_TASK_CORE       1
#define BB_CORE_TASK_PRIO       10
#define BB_CORE_TASK_STACK      4096
#define BB_CORE_TICK_WAIT_MS    10U

#define BB_BMI_TASK_CORE        1
#define BB_BMI_TASK_PRIO        9
#define BB_BMI_TASK_STACK       3072
#define BB_BMI_PERIOD_MS        10U
#define BB_BMI_PHASE_OFFSET_MS  5U           /* +5 ms offset from MPU6050 */

#define BB_MPU_TASK_CORE        1
#define BB_MPU_TASK_PRIO        8
#define BB_MPU_TASK_STACK       3072
#define BB_MPU_PERIOD_MS        10U

#define BB_WRITER_TASK_CORE     0
#define BB_WRITER_TASK_PRIO     6
#define BB_WRITER_TASK_STACK    8192

#endif /* BOARD_CONFIG_H */
