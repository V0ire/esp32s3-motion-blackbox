#include "app_tasks.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "board_config.h"
#include "blackbox_imu_i2c.h"

static const char *TAG = "app_mpu";

void app_mpu_task(void *pvParameters)
{
    app_task_ctx_t *ctx = (app_task_ctx_t *)pvParameters;
    if (ctx == NULL || ctx->q_samples == NULL) {
        ESP_LOGE(TAG, "Invalid task context — exiting");
        vTaskDelete(NULL);
        return;
    }

    TickType_t last_wake = xTaskGetTickCount();
    while (true) {
        if (xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(BB_MPU_PERIOD_MS)) == pdFALSE) {
            last_wake = xTaskGetTickCount();
        }

        bb_mpu6050_sample_t raw;
        if (bb_mpu6050_read_sample(&raw) != ESP_OK) {
            __atomic_fetch_add(&ctx->mpu_err_cnt, 1U, __ATOMIC_RELAXED);
            continue;
        }

        /* core_fsm_task sets the monotonic timestamp on dequeue. */
        bb_sample_t sample = {
            .sensor = BB_SENSOR_0,
            .valid = 1U,
            .timestamp_us = 0ULL,
            .accel_mg = { raw.accel_x_mg, raw.accel_y_mg, raw.accel_z_mg },
            .gyro_mdps = { raw.gyro_x_mdps, raw.gyro_y_mdps, raw.gyro_z_mdps }
        };

        if (xQueueSend(ctx->q_samples, &sample, 0) != pdTRUE) {
            __atomic_fetch_add(&ctx->mpu_drop_cnt, 1U, __ATOMIC_RELAXED);
        }
    }
}
