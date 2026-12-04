#ifndef BLACKBOX_INTERFACE_H
#define BLACKBOX_INTERFACE_H

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Operational state shown on the SoftAP portal and 128x32 OLED. */
typedef enum {
    BB_STATE_BOOT = 0,
    BB_STATE_IDLE,
    BB_STATE_RECORDING,
    BB_STATE_FAULT
} bb_sys_state_t;

/** Status snapshot shared between core_fsm_task, Wi-Fi SoftAP, HTTP, and OLED. */
typedef struct {
    bb_sys_state_t state;
    bool imu_i2c_ok;
    bool imu_spi_ok;
    bool sd_ok;
    uint32_t event_count;
    bool ap_active;
    uint8_t connected_clients;
} bb_interface_status_t;

/** Configure the 128x32 SSD1306 OLED pins before bb_interface_init(). Pass GPIO_NUM_NC to disable. */
void bb_interface_set_oled_i2c(i2c_port_t i2c_port, gpio_num_t sda_io, gpio_num_t scl_io, uint8_t addr);

/** Return remaining stack high-water mark in bytes for ui_oled_task (0 if not started). */
uint32_t bb_interface_get_ui_stack_hwm_bytes(void);

/** Initialize OLED (optional), netif, event loop, and Wi-Fi SoftAP driver. Returns ESP_OK or error. */
esp_err_t bb_interface_init(void);

/** Start Wi-Fi SoftAP, Core 0 HTTP portal with reader-lease downloads, and 2 Hz OLED task. */
esp_err_t bb_interface_start(void);

/** Update subsystem status fields under the internal spinlock. */
void bb_interface_update_status(const bb_interface_status_t *new_status);

/** Read a consistent copy of the status snapshot under the internal spinlock. */
bb_interface_status_t bb_interface_get_status(void);

#ifdef __cplusplus
}
#endif

#endif /* BLACKBOX_INTERFACE_H */
