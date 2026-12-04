#include "app_tasks.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "board_config.h"
#include "blackbox_imu_spi.h"

static const char *TAG = "app_bmi";

void app_bmi_task(void *pvParameters)
{
    app_task_ctx_t *ctx = (app_task_ctx_t *)pvParameters;
    if (ctx == NULL || ctx->q_samples == NULL) {
        ESP_LOGE(TAG, "Invalid task context — exiting");
        vTaskDelete(NULL);
        return;
    }

    /* Offset +5 ms from mpu_acq_task for evenly spaced 200 rec/s delivery. */
    if (BB_BMI_PHASE_OFFSET_MS > 0U) {
        vTaskDelay(pdMS_TO_TICKS(BB_BMI_PHASE_OFFSET_MS));
    }

    TickType_t last_wake = xTaskGetTickCount();
    while (true) {
        if (xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(BB_BMI_PERIOD_MS)) == pdFALSE) {
            last_wake = xTaskGetTickCount();
        }

        bb_bmi160_sample_t raw;
        if (bb_bmi160_read_sample(&raw) != ESP_OK) {
            __atomic_fetch_add(&ctx->bmi_err_cnt, 1U, __ATOMIC_RELAXED);
            continue;
        }

        /* core_fsm_task sets the monotonic timestamp on dequeue; BMI160 is accel-only. */
        bb_sample_t sample = {
            .sensor = BB_SENSOR_1,
            .valid = 1U,
            .timestamp_us = 0ULL,
            .accel_mg = { raw.accel_x_mg, raw.accel_y_mg, raw.accel_z_mg },
            .gyro_mdps = { 0, 0, 0 }
        };

        if (xQueueSend(ctx->q_samples, &sample, 0) != pdTRUE) {
            __atomic_fetch_add(&ctx->bmi_drop_cnt, 1U, __ATOMIC_RELAXED);
        }
    }
}
