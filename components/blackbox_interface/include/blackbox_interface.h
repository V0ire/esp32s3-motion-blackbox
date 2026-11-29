#ifndef BLACKBOX_INTERFACE_H
#define BLACKBOX_INTERFACE_H

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Operational system state displayed over SoftAP HTTP and local LED/OLED. */
typedef enum {
    BB_STATE_BOOT = 0,
    BB_STATE_IDLE,
    BB_STATE_RECORDING,
    BB_STATE_FAULT
} bb_sys_state_t;

/** Thread-safe combined status snapshot from blackbox_core and Wi-Fi SoftAP. */
typedef struct {
    bb_sys_state_t state;
    bool imu_i2c_ok;
    bool imu_spi_ok;
    bool sd_ok;
    uint32_t event_count;
    bool ap_active;
    uint8_t connected_clients;
} bb_interface_status_t;

/**
 * @brief Optionally configure the status LED GPIO before calling bb_interface_init().
 *        Defaults to GPIO_NUM_NC (no GPIO driven until verified on physical hardware).
 */
void bb_interface_set_led_gpio(gpio_num_t led_gpio);

/**
 * @brief Initialize network interfaces, Wi-Fi SoftAP driver, and optional status LED.
 *        Safely tolerates pre-initialized esp_netif and default event loop.
 */
esp_err_t bb_interface_init(void);

/**
 * @brief Start Wi-Fi SoftAP, HTTP server (with Phase 11 reader-lease downloads), and UI task.
 */
esp_err_t bb_interface_start(void);

/**
 * @brief Update core/subsystem status fields safely via internal spinlock.
 */
void bb_interface_update_status(const bb_interface_status_t *new_status);

/**
 * @brief Read a coherent copy of the latest status snapshot safely via internal spinlock.
 */
bb_interface_status_t bb_interface_get_status(void);

#ifdef __cplusplus
}
#endif

#endif /* BLACKBOX_INTERFACE_H */
