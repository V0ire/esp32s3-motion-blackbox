#ifndef APP_TASKS_H
#define APP_TASKS_H

#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "blackbox_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Frozen event write request sent from Core 1 (core_fsm_task) to Core 0 (app_storage_task). */
typedef struct {
    bb_job_t job;
    uint32_t event_id;
    uint32_t trig_flags;
} bb_write_req_t;

/** Completion token and write result sent from Core 0 to Core 1. */
typedef struct {
    uint64_t token;
    bb_completion_t result;
} bb_write_done_t;

/** Shared queue handles and atomic diagnostic counters passed to application tasks. */
typedef struct {
    QueueHandle_t q_samples;
    QueueHandle_t q_write_req;
    QueueHandle_t q_write_done;
    uint32_t mpu_err_cnt;
    uint32_t mpu_drop_cnt;
    uint32_t bmi_err_cnt;
    uint32_t bmi_drop_cnt;
    uint32_t last_write_ms;
} app_task_ctx_t;

/** Core 1, Prio 8 (100 Hz): read MPU6050 over I2C0 and send samples to q_samples. */
void app_mpu_task(void *pvParameters);

/** Core 1, Prio 9 (100 Hz, +5 ms offset): read BMI160 over SPI3 and send samples to q_samples. */
void app_bmi_task(void *pvParameters);

/** Core 0, Prio 6: receive frozen events from q_write_req and write CSV files to microSD. */
void app_storage_task(void *pvParameters);

#ifdef __cplusplus
}
#endif

#endif /* APP_TASKS_H */
