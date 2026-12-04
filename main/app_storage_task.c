#include "app_tasks.h"

#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "board_config.h"
#include "blackbox_storage.h"

static const char *TAG = "app_storage";

/* Placed in N16R8 8 MB Octal PSRAM (80 KiB for 5s+5s = 2001 samples) to preserve internal DIRAM */
EXT_RAM_BSS_ATTR static bb_storage_sample_t s_writer_samples[BB_EVENT_CAPACITY];

static uint8_t map_core_sensor_to_storage(bb_core_sensor_id_t sensor)
{
    if (sensor == BB_SENSOR_0) {
        return (uint8_t)BB_SENSOR_MPU6050_I2C;
    }
    if (sensor == BB_SENSOR_1) {
        return (uint8_t)BB_SENSOR_BMI160_SPI;
    }
    return (uint8_t)BB_SENSOR_NONE;
}

void app_storage_task(void *pvParameters)
{
    app_task_ctx_t *ctx = (app_task_ctx_t *)pvParameters;
    if (ctx == NULL || ctx->q_write_req == NULL || ctx->q_write_done == NULL) {
        ESP_LOGE(TAG, "Invalid task context — exiting");
        vTaskDelete(NULL);
        return;
    }

    bb_write_req_t req;
    while (true) {
        if (xQueueReceive(ctx->q_write_req, &req, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        bb_write_done_t done = {
            .token = req.job.token,
            .result = BB_COMPLETE_FAIL
        };

        if (req.job.samples != NULL && req.job.count > 0U && req.job.count <= BB_EVENT_CAPACITY) {
            for (uint32_t i = 0U; i < req.job.count; i++) {
                const bb_sample_t *src = &req.job.samples[i];
                bb_storage_sample_t *dst = &s_writer_samples[i];
                int64_t diff_us = (int64_t)src->timestamp_us - (int64_t)req.job.trigger_timestamp_us;

                dst->timestamp_us = src->timestamp_us;
                dst->offset_ms    = (int32_t)(diff_us / 1000LL);
                dst->sensor_id    = map_core_sensor_to_storage(src->sensor);
                dst->accel_x_mg   = src->accel_mg[0];
                dst->accel_y_mg   = src->accel_mg[1];
                dst->accel_z_mg   = src->accel_mg[2];
                dst->gyro_x_mdps  = src->gyro_mdps[0];
                dst->gyro_y_mdps  = src->gyro_mdps[1];
                dst->gyro_z_mdps  = src->gyro_mdps[2];
            }

            size_t post_samples = 0U;
            if (req.job.count > (req.job.pre_count + 1U)) {
                post_samples = (size_t)(req.job.count - req.job.pre_count - 1U);
            }

            bb_event_record_t record = {
                .format_version       = BB_STORAGE_FORMAT_VERSION,
                .sample_rate_hz       = BB_SAMPLE_RATE_HZ,
                .event_id             = req.event_id,
                .trigger_timestamp_us = req.job.trigger_timestamp_us,
                .flags                = req.trig_flags,
                .pre_event_samples    = (size_t)req.job.pre_count,
                .post_event_samples   = post_samples,
                .sample_count         = (size_t)req.job.count,
                .samples              = s_writer_samples
            };

            char final_path[BB_STORAGE_MAX_PATH_LEN];
            int64_t t0 = esp_timer_get_time();
            esp_err_t err = bb_storage_write_event(&record, final_path, sizeof(final_path));
            int64_t dt_ms = (esp_timer_get_time() - t0) / 1000LL;
            uint32_t write_ms = (dt_ms > 0) ? (uint32_t)dt_ms : 0U;
            __atomic_store_n(&ctx->last_write_ms, write_ms, __ATOMIC_RELAXED);

            if (err == ESP_OK) {
                done.result = BB_COMPLETE_OK;
                ESP_LOGI(TAG, "Saved event %lu -> %s (%lu samples in %lu ms)",
                         (unsigned long)req.event_id, final_path,
                         (unsigned long)req.job.count, (unsigned long)write_ms);
            } else {
                ESP_LOGE(TAG, "Failed to save event %lu (%s, %lu ms)",
                         (unsigned long)req.event_id, esp_err_to_name(err),
                         (unsigned long)write_ms);
            }
        }

        (void)xQueueSend(ctx->q_write_done, &done, portMAX_DELAY);
    }
}
