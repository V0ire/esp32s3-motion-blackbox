#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs_flash.h"

#include "board_config.h"
#include "blackbox_core.h"
#include "blackbox_imu_i2c.h"
#include "blackbox_imu_spi.h"
#include "blackbox_interface.h"
#include "blackbox_storage.h"

static const char *TAG = "bb_main";

_Static_assert(BB_EVENT_CAPACITY <= BB_STORAGE_MAX_SAMPLES,
               "BB_EVENT_CAPACITY must not exceed BB_STORAGE_MAX_SAMPLES");

#define BB_BOOT_SCAN_MAX_FILES  128U
#define BB_STATUS_PUSH_TICKS    50U  /* 50 * 10 ms = 500 ms (2 Hz) */

typedef struct {
    bb_job_t job;
    uint32_t event_id;
} bb_write_req_t;

typedef struct {
    uint64_t token;
    bb_completion_t result;
} bb_write_done_t;

/* Single-owner Core 1 static buffers (zero heap allocation in capture loop). */
static bb_core_t s_core;
static uint8_t s_history_mem[(BB_PRE_COUNT + 1U) * sizeof(bb_sample_t) + 1U];
static bb_sample_t s_event_buf[BB_EVENT_CAPACITY];

/* Core 0 writer static staging buffer. */
static bb_storage_sample_t s_writer_samples[BB_EVENT_CAPACITY];
static char s_boot_scan_files[BB_BOOT_SCAN_MAX_FILES][BB_STORAGE_MAX_FILENAME_LEN];

static QueueHandle_t s_q_write_req = NULL;
static QueueHandle_t s_q_write_done = NULL;

static bool s_mpu_ok = false;
static bool s_bmi160_ok = false;
static bool s_sd_ok = false;
static uint32_t s_next_event_id = 1UL;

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

static uint32_t discover_next_event_id(void)
{
    size_t count = 0U;
    uint32_t max_id = 0UL;

    if (bb_storage_list_completed_events(s_boot_scan_files, BB_BOOT_SCAN_MAX_FILES, &count) != ESP_OK) {
        return 1UL;
    }

    for (size_t i = 0U; i < count; i++) {
        /* Validated 8.3 name: "E<7-HEX>.CSV" */
        unsigned long parsed = strtoul(&s_boot_scan_files[i][1], NULL, 16);
        if (parsed <= BB_STORAGE_MAX_EVENT_ID && (uint32_t)parsed > max_id) {
            max_id = (uint32_t)parsed;
        }
    }

    if (max_id >= BB_STORAGE_MAX_EVENT_ID) {
        return 0UL; /* Exhausted */
    }
    return max_id + 1UL;
}

static bb_sys_state_t map_interface_state(const bb_status_t *st)
{
    if (!s_sd_ok || (!s_mpu_ok && !s_bmi160_ok)) {
        return BB_STATE_FAULT;
    }
    if (st->state == BB_STATE_POST_CAPTURE ||
        st->state == BB_STATE_EVENT_READY ||
        st->state == BB_STATE_EVENT_LEASED) {
        return BB_STATE_RECORDING;
    }
    return BB_STATE_IDLE;
}

/* =========================================================================
 * Core 0: Asynchronous MicroSD Writer Task
 * ========================================================================= */
static void storage_writer_task(void *pvParameters)
{
    (void)pvParameters;
    bb_write_req_t req;

    while (true) {
        if (xQueueReceive(s_q_write_req, &req, portMAX_DELAY) != pdTRUE) {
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
                /* ponytail: zero-fill gyro in MVP writer adapter to keep bb_sample_t at 32 B */
                dst->gyro_x_mdps  = 0;
                dst->gyro_y_mdps  = 0;
                dst->gyro_z_mdps  = 0;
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
                .flags                = (uint32_t)BB_EVENT_FLAG_TRIG_I2C,
                .pre_event_samples    = (size_t)req.job.pre_count,
                .post_event_samples   = post_samples,
                .sample_count         = (size_t)req.job.count,
                .samples              = s_writer_samples
            };

            char final_path[BB_STORAGE_MAX_PATH_LEN];
            esp_err_t err = bb_storage_write_event(&record, final_path, sizeof(final_path));
            if (err == ESP_OK) {
                done.result = BB_COMPLETE_OK;
                ESP_LOGI(TAG, "Saved event %lu -> %s (%lu samples)",
                         (unsigned long)req.event_id, final_path, (unsigned long)req.job.count);
            } else {
                ESP_LOGE(TAG, "Failed to save event %lu (%s)",
                         (unsigned long)req.event_id, esp_err_to_name(err));
            }
        }

        (void)xQueueSend(s_q_write_done, &done, portMAX_DELAY);
    }
}

/* =========================================================================
 * Core 1: 100 Hz Real-Time Sensor Capture & blackbox_core Owner Task
 * ========================================================================= */
static void capture_core_task(void *pvParameters)
{
    (void)pvParameters;
    TickType_t last_wake = xTaskGetTickCount();
    uint32_t tick_counter = 0U;

    while (true) {
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(BB_CAPTURE_PERIOD_MS));

        /* 1. Process storage completion reply (non-blocking) to unlock event_buf. */
        bb_write_done_t done;
        if (xQueueReceive(s_q_write_done, &done, 0) == pdTRUE) {
            (void)bb_complete(&s_core, done.token, done.result);
        }

        /* 2. Read MPU6050 (I2C_NUM_0) -> BB_SENSOR_0 */
        if (s_mpu_ok) {
            bb_mpu6050_sample_t mpu;
            if (bb_mpu6050_read_sample(&mpu) == ESP_OK && mpu.timestamp_us >= 0) {
                bb_sample_t s0 = {
                    .sensor = BB_SENSOR_0,
                    .valid = 1U,
                    .timestamp_us = (uint64_t)mpu.timestamp_us,
                    .accel_mg = { mpu.accel_x_mg, mpu.accel_y_mg, mpu.accel_z_mg }
                };
                (void)bb_ingest(&s_core, &s0);
            }
        }

        /* 3. Read BMI160 (SPI3_HOST) -> BB_SENSOR_1 */
        if (s_bmi160_ok) {
            bb_bmi160_sample_t bmi;
            if (bb_bmi160_read_sample(&bmi) == ESP_OK && bmi.timestamp_us >= 0) {
                bb_sample_t s1 = {
                    .sensor = BB_SENSOR_1,
                    .valid = 1U,
                    .timestamp_us = (uint64_t)bmi.timestamp_us,
                    .accel_mg = { bmi.accel_x_mg, bmi.accel_y_mg, bmi.accel_z_mg }
                };
                (void)bb_ingest(&s_core, &s1);
            }
        }

        /* 4. Advance core monotonic clock (expires finite post-capture timeout). */
        int64_t now_us = esp_timer_get_time();
        if (now_us >= 0) {
            (void)bb_tick(&s_core, (uint64_t)now_us);
        }

        /* 5. Non-blocking handoff when a frozen event is ready. */
        bb_job_t job;
        if (bb_take_event(&s_core, &job) == BB_OK) {
            if (s_sd_ok && s_next_event_id >= 1UL && s_next_event_id <= BB_STORAGE_MAX_EVENT_ID) {
                bb_write_req_t req = {
                    .job = job,
                    .event_id = s_next_event_id
                };
                if (xQueueSend(s_q_write_req, &req, 0) == pdTRUE) {
                    s_next_event_id++;
                } else {
                    (void)bb_complete(&s_core, job.token, BB_COMPLETE_FAIL);
                }
            } else {
                /* Storage unavailable or event_id exhausted: release lease immediately. */
                (void)bb_complete(&s_core, job.token, BB_COMPLETE_FAIL);
            }
        }

        /* 6. Push coherent status snapshot to SoftAP/LED at 2 Hz. */
        if ((++tick_counter % BB_STATUS_PUSH_TICKS) == 0U) {
            bb_status_t st = bb_status(&s_core);
            bb_interface_status_t ui_st = {
                .state = map_interface_state(&st),
                .imu_i2c_ok = s_mpu_ok,
                .imu_spi_ok = s_bmi160_ok,
                .sd_ok = (bb_storage_get_status() == BB_STORAGE_STATUS_READY),
                .event_count = (uint32_t)st.completed_ok,
                .ap_active = false,
                .connected_clients = 0U
            };
            bb_interface_update_status(&ui_st);
        }
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "ESP32-S3 Motion Event Black Box starting...");

    /* 0. Initialize NVS before Wi-Fi PHY so RF calibration data persists cleanly. */
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Erasing NVS partition (%s)", esp_err_to_name(nvs_err));
        (void)nvs_flash_erase();
        nvs_err = nvs_flash_init();
    }
    if (nvs_err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_flash_init failed (%s) — continuing without NVS", esp_err_to_name(nvs_err));
    }

    /* 1. Bring up SoftAP + HTTP + local status first so DEGRADED telemetry is always reachable. */
    bb_interface_set_led_gpio(BB_LED_PIN);
    esp_err_t err = bb_interface_init();
    if (err == ESP_OK) {
        err = bb_interface_start();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Interface startup failed (%s)", esp_err_to_name(err));
    }

    /* 2. Mount SD card (SPI2_HOST) if physical pins are configured. */
    if (BB_SD_PIN_CS == GPIO_NUM_NC) {
        ESP_LOGW(TAG, "SD pins TBD (GPIO_NUM_NC) — running in DEGRADED (no storage) mode");
    } else {
        /* Enable internal pull-ups on SDSPI lines to aid passive SD breakouts (e.g. 16-pin HW-203). */
        (void)gpio_set_pull_mode(BB_SD_PIN_MOSI, GPIO_PULLUP_ONLY);
        (void)gpio_set_pull_mode(BB_SD_PIN_MISO, GPIO_PULLUP_ONLY);
        (void)gpio_set_pull_mode(BB_SD_PIN_SCLK, GPIO_PULLUP_ONLY);
        (void)gpio_set_pull_mode(BB_SD_PIN_CS,   GPIO_PULLUP_ONLY);

        bb_storage_config_t sd_cfg = BB_STORAGE_CONFIG_DEFAULT();
        sd_cfg.host_id        = BB_SD_SPI_HOST;
        sd_cfg.gpio_mosi      = BB_SD_PIN_MOSI;
        sd_cfg.gpio_miso      = BB_SD_PIN_MISO;
        sd_cfg.gpio_sclk      = BB_SD_PIN_SCLK;
        sd_cfg.gpio_cs        = BB_SD_PIN_CS;
        sd_cfg.max_open_files = BB_SD_MAX_OPEN_FILES;
        sd_cfg.max_freq_khz   = BB_SD_MAX_FREQ_KHZ;

        if (bb_storage_init(&sd_cfg) == ESP_OK && bb_storage_self_test() == ESP_OK) {
            s_sd_ok = true;
            s_next_event_id = discover_next_event_id();
            ESP_LOGI(TAG, "microSD ready; next event_id = %lu", (unsigned long)s_next_event_id);
        } else {
            ESP_LOGE(TAG, "microSD init/self-test failed (status=%s)",
                     bb_storage_status_to_str(bb_storage_get_status()));
        }
    }

    /* 3. Init MPU6050 (I2C_NUM_0) if physical pins are configured. */
    if (BB_MPU_PIN_SDA != GPIO_NUM_NC && BB_MPU_PIN_SCL != GPIO_NUM_NC) {
        bb_mpu6050_config_t mpu_cfg = BB_MPU6050_CONFIG_DEFAULT();
        mpu_cfg.i2c_port     = BB_MPU_I2C_PORT;
        mpu_cfg.sda_io_num   = BB_MPU_PIN_SDA;
        mpu_cfg.scl_io_num   = BB_MPU_PIN_SCL;
        mpu_cfg.dev_addr     = BB_MPU_I2C_ADDR;
        mpu_cfg.scl_speed_hz = BB_MPU_SCL_HZ;

        if (bb_mpu6050_init(&mpu_cfg) == ESP_OK && bb_mpu6050_self_test() == ESP_OK) {
            s_mpu_ok = true;
            bb_mpu6050_sample_t s = {0};
            if (bb_mpu6050_read_sample(&s) == ESP_OK) {
                ESP_LOGI(TAG, "MPU6050 boot sample: ax=%ld ay=%ld az=%ld mg",
                         (long)s.accel_x_mg, (long)s.accel_y_mg, (long)s.accel_z_mg);
            }
        } else {
            ESP_LOGE(TAG, "MPU6050 init/self-test failed");
        }
    } else {
        ESP_LOGW(TAG, "MPU6050 pins TBD (GPIO_NUM_NC)");
    }

    /* 4. Init BMI160 (SPI3_HOST) if physical pins are configured. */
    if (BB_BMI160_PIN_CS != GPIO_NUM_NC) {
        bb_bmi160_config_t bmi_cfg = BB_BMI160_CONFIG_DEFAULT();
        bmi_cfg.host_id        = BB_BMI160_SPI_HOST;
        bmi_cfg.mosi_io_num    = BB_BMI160_PIN_MOSI;
        bmi_cfg.miso_io_num    = BB_BMI160_PIN_MISO;
        bmi_cfg.sclk_io_num    = BB_BMI160_PIN_SCLK;
        bmi_cfg.cs_io_num      = BB_BMI160_PIN_CS;
        bmi_cfg.clock_speed_hz = BB_BMI160_CLK_HZ;

        if (bb_bmi160_init(&bmi_cfg) == ESP_OK && bb_bmi160_self_test() == ESP_OK) {
            s_bmi160_ok = true;
            bb_bmi160_sample_t s = {0};
            if (bb_bmi160_read_sample(&s) == ESP_OK) {
                ESP_LOGI(TAG, "BMI160 boot sample: ax=%ld ay=%ld az=%ld mg",
                         (long)s.accel_x_mg, (long)s.accel_y_mg, (long)s.accel_z_mg);
            }
        } else {
            ESP_LOGE(TAG, "BMI160 init/self-test failed");
        }
    } else {
        ESP_LOGW(TAG, "BMI160 pins TBD (GPIO_NUM_NC)");
    }

    /* 5. Initialize single-owner blackbox_core with static bounded buffers. */
    bb_config_t core_cfg = {
        .trigger_sensor = BB_SENSOR_0,
        .high_mg        = BB_TRIG_HIGH_MG,
        .low_mg         = BB_TRIG_LOW_MG,
        .streak         = BB_TRIG_STREAK,
        .pre_count      = BB_PRE_COUNT,
        .post_count     = BB_POST_COUNT,
        .max_post_us    = BB_MAX_POST_US
    };
    if (bb_core_init(&s_core, &core_cfg, s_history_mem, (uint32_t)sizeof(s_history_mem),
                     s_event_buf, BB_EVENT_CAPACITY) != BB_OK) {
        ESP_LOGE(TAG, "bb_core_init failed — halting task startup");
        return;
    }

    /* 6. Create FreeRTOS handoff queues and dual-core tasks. */
    s_q_write_req  = xQueueCreate(1, sizeof(bb_write_req_t));
    s_q_write_done = xQueueCreate(1, sizeof(bb_write_done_t));
    if (s_q_write_req == NULL || s_q_write_done == NULL) {
        ESP_LOGE(TAG, "Queue creation failed");
        return;
    }

    BaseType_t ok_w = xTaskCreatePinnedToCore(
        storage_writer_task, "storage_writer",
        BB_WRITER_TASK_STACK, NULL, BB_WRITER_TASK_PRIO, NULL, BB_WRITER_TASK_CORE);
    BaseType_t ok_c = xTaskCreatePinnedToCore(
        capture_core_task, "capture_core",
        BB_CAPTURE_TASK_STACK, NULL, BB_CAPTURE_TASK_PRIO, NULL, BB_CAPTURE_TASK_CORE);

    if (ok_w != pdPASS || ok_c != pdPASS) {
        ESP_LOGE(TAG, "FreeRTOS task creation failed");
        return;
    }

    ESP_LOGI(TAG, "System tasks running (MPU=%d, BMI160=%d, SD=%d)",
             (int)s_mpu_ok, (int)s_bmi160_ok, (int)s_sd_ok);
}
