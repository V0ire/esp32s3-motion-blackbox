#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs_flash.h"

#include "app_tasks.h"
#include "board_config.h"
#include "blackbox_core.h"
#include "blackbox_imu_i2c.h"
#include "blackbox_imu_spi.h"
#include "blackbox_interface.h"
#include "blackbox_storage.h"

static const char *TAG = "bb_main";

_Static_assert(BB_EVENT_CAPACITY <= BB_STORAGE_MAX_SAMPLES,
               "BB_EVENT_CAPACITY must not exceed BB_STORAGE_MAX_SAMPLES");
_Static_assert(sizeof(bb_sample_t) == 40U,
               "bb_sample_t size must stay 40 bytes");

#define BB_UI_PUSH_PERIOD_US    500000LL     /* 2 Hz status push */
#define BB_DIAG_PERIOD_US       10000000LL   /* 10 s RTOS telemetry log */
#define BB_IMU_FAULT_TIMEOUT_US 500000LL     /* 500 ms without samples marks IMU offline */

/* Single-owner Core 1 buffers: large 5s+5s ring & event bank in N16R8 Octal PSRAM (120 KiB) */
static bb_core_t s_core;
EXT_RAM_BSS_ATTR static uint8_t s_history_mem[(BB_PRE_COUNT + 1U) * sizeof(bb_sample_t) + 1U];
EXT_RAM_BSS_ATTR static bb_sample_t s_event_buf[BB_EVENT_CAPACITY];

/* Static FreeRTOS queue control blocks & backing storage (zero heap allocation) */
static StaticQueue_t s_q_samples_cb;
static uint8_t s_q_samples_mem[BB_SAMPLE_QUEUE_DEPTH * sizeof(bb_sample_t)];
static StaticQueue_t s_q_req_cb;
static uint8_t s_q_req_mem[sizeof(bb_write_req_t)];
static StaticQueue_t s_q_done_cb;
static uint8_t s_q_done_mem[sizeof(bb_write_done_t)];

static app_task_ctx_t s_task_ctx;
static TaskHandle_t s_h_core = NULL;
static TaskHandle_t s_h_mpu = NULL;
static TaskHandle_t s_h_bmi = NULL;
static TaskHandle_t s_h_writer = NULL;

static bool s_mpu_ok = false;
static bool s_bmi160_ok = false;
static bool s_sd_ok = false;
static bb_core_sensor_id_t s_trigger_sensor = BB_SENSOR_0;
static uint8_t s_active_imus = 0U;
static uint32_t s_next_event_id = 1UL;
static uint32_t s_stored_event_count = 0UL;

static uint32_t task_hwm_bytes(TaskHandle_t handle)
{
    if (handle == NULL) {
        return 0U;
    }
    return (uint32_t)uxTaskGetStackHighWaterMark(handle) * (uint32_t)sizeof(StackType_t);
}

static void discover_boot_events(void)
{
    uint32_t max_id = 0UL;
    size_t count = 0U;

    if (bb_storage_find_max_event_id(&max_id, &count) != ESP_OK) {
        s_stored_event_count = 0UL;
        s_next_event_id = 1UL;
        return;
    }

    s_stored_event_count = (uint32_t)count;
    s_next_event_id = (max_id >= BB_STORAGE_MAX_EVENT_ID) ? 0UL : (max_id + 1UL);
}

static int init_core_for_topology(bb_core_sensor_id_t trig_sensor, uint8_t active_imus)
{
    /* Halve record window in single-IMU mode (100 rec/s) so ~5s+5s stays under BB_MAX_POST_US. */
    uint32_t pre_count = (active_imus == 1U) ? (BB_PRE_COUNT / 2U) : BB_PRE_COUNT;
    uint32_t post_count = (active_imus == 1U) ? (BB_POST_COUNT / 2U) : BB_POST_COUNT;

    bb_config_t core_cfg = {
        .trigger_sensor = trig_sensor,
        .high_mg        = BB_TRIG_HIGH_MG,
        .low_mg         = BB_TRIG_LOW_MG,
        .streak         = BB_TRIG_STREAK,
        .pre_count      = pre_count,
        .post_count     = post_count,
        .max_post_us    = BB_MAX_POST_US
    };

    memset(&s_core, 0, sizeof(s_core));
    int rc = bb_core_init(&s_core, &core_cfg, s_history_mem, (uint32_t)sizeof(s_history_mem),
                          s_event_buf, BB_EVENT_CAPACITY);
    if (rc == BB_OK) {
        s_trigger_sensor = trig_sensor;
        s_active_imus = active_imus;
    }
    return rc;
}

static bb_sys_state_t map_interface_state(const bb_status_t *st, bool sd_live,
                                          bool mpu_live, bool bmi_live)
{
    if (!sd_live || (!mpu_live && !bmi_live)) {
        return BB_STATE_FAULT;
    }
    if (st != NULL && (st->state == BB_STATE_POST_CAPTURE ||
                       st->state == BB_STATE_EVENT_READY ||
                       st->state == BB_STATE_EVENT_LEASED)) {
        return BB_STATE_RECORDING;
    }
    return BB_STATE_IDLE;
}

static void push_interface_status(const bb_status_t *st, bool sd_live,
                                  bool mpu_live, bool bmi_live)
{
    bb_interface_status_t ui_st = {
        .state = map_interface_state(st, sd_live, mpu_live, bmi_live),
        .imu_i2c_ok = mpu_live,
        .imu_spi_ok = bmi_live,
        .sd_ok = sd_live,
        .event_count = s_stored_event_count,
        .ap_active = false,
        .connected_clients = 0U
    };
    bb_interface_update_status(&ui_st);
}

static uint64_t next_monotonic_us(uint64_t *io_last_ts)
{
    int64_t now_i64 = esp_timer_get_time();
    uint64_t now_us = (now_i64 > 0) ? (uint64_t)now_i64 : 1ULL;
    if (now_us <= *io_last_ts) {
        now_us = *io_last_ts + 1ULL;
    }
    *io_last_ts = now_us;
    return now_us;
}

/* =========================================================================
 * Core 1 (Prio 10): Event-Driven Core FSM & Sole Monotonic Clock Authority
 * ========================================================================= */
static void core_fsm_task(void *pvParameters)
{
    app_task_ctx_t *ctx = (app_task_ctx_t *)pvParameters;
    uint64_t last_owner_ts = 0ULL;
    int64_t boot_us = esp_timer_get_time();
    int64_t last_ui_push_us = boot_us;
    int64_t last_diag_us = boot_us;
    int64_t last_mpu_us = boot_us;
    int64_t last_bmi_us = boot_us;
    uint64_t last_diag_accepted = 0ULL;
    uint32_t ingest_err_cnt = 0U;
    bool mpu_live = s_mpu_ok;
    bool bmi_live = s_bmi160_ok;
    bool status_dirty = true;

    while (true) {
        /* 1. Wait for producer sample (or wake every 10 ms to advance bb_tick deadline). */
        bb_sample_t sample;
        if (xQueueReceive(ctx->q_samples, &sample, pdMS_TO_TICKS(BB_CORE_TICK_WAIT_MS)) == pdTRUE) {
            uint32_t drained = 0U;
            do {
                sample.timestamp_us = next_monotonic_us(&last_owner_ts);
                int ing_rc = bb_ingest(&s_core, &sample);
                if (ing_rc == BB_OK) {
                    if (sample.sensor == BB_SENSOR_0) {
                        last_mpu_us = (int64_t)sample.timestamp_us;
                        if (!mpu_live) {
                            mpu_live = true;
                            status_dirty = true;
                        }
                    } else if (sample.sensor == BB_SENSOR_1) {
                        last_bmi_us = (int64_t)sample.timestamp_us;
                        if (!bmi_live) {
                            bmi_live = true;
                            status_dirty = true;
                        }
                    }
                } else {
                    ingest_err_cnt++;
                    if (ingest_err_cnt <= 5U || (ingest_err_cnt % 100U) == 0U) {
                        ESP_LOGW(TAG, "bb_ingest failed (%d, total=%lu)",
                                 ing_rc, (unsigned long)ingest_err_cnt);
                    }
                }
                drained++;
            } while (drained < BB_SAMPLE_QUEUE_DEPTH &&
                     xQueueReceive(ctx->q_samples, &sample, 0) == pdTRUE);
        }

        /* 2. Advance core clock AFTER draining q_samples so future samples stay monotonic. */
        uint64_t tick_us = next_monotonic_us(&last_owner_ts);
        int tick_rc = bb_tick(&s_core, tick_us);
        if (tick_rc != BB_OK) {
            ESP_LOGW(TAG, "bb_tick failed (%d)", tick_rc);
        }

        int64_t now_us = esp_timer_get_time();
        if (s_mpu_ok && mpu_live && (now_us - last_mpu_us) >= BB_IMU_FAULT_TIMEOUT_US) {
            mpu_live = false;
            status_dirty = true;
            ESP_LOGW(TAG, "MPU6050 stream timeout — marking I2C IMU offline");
        }
        if (s_bmi160_ok && bmi_live && (now_us - last_bmi_us) >= BB_IMU_FAULT_TIMEOUT_US) {
            bmi_live = false;
            status_dirty = true;
            ESP_LOGW(TAG, "BMI160 stream timeout — marking SPI IMU offline");
        }

        /* 3. Process storage completion reply (non-blocking) to unlock event_buf. */
        bb_write_done_t done;
        if (xQueueReceive(ctx->q_write_done, &done, 0) == pdTRUE) {
            int comp_rc = bb_complete(&s_core, done.token, done.result);
            if (comp_rc != BB_OK) {
                ESP_LOGE(TAG, "bb_complete failed (%d, token=%llu)",
                         comp_rc, (unsigned long long)done.token);
            }
            if (done.result == BB_COMPLETE_OK) {
                s_stored_event_count++;
                if (s_next_event_id >= 1UL && s_next_event_id < BB_STORAGE_MAX_EVENT_ID) {
                    s_next_event_id++;
                } else {
                    s_next_event_id = 0UL;
                }
            }
            status_dirty = true;
        }

        /* 4. Runtime IMU trigger fallback and single-IMU window adjustment when idle. */
        uint8_t desired_active = (uint8_t)((mpu_live ? 1U : 0U) + (bmi_live ? 1U : 0U));
        bb_core_sensor_id_t desired_trig = (!mpu_live && bmi_live) ? BB_SENSOR_1 : BB_SENSOR_0;
        if (desired_active > 0U &&
            (desired_active != s_active_imus || desired_trig != s_trigger_sensor)) {
            bb_status_t st_chk = bb_status(&s_core);
            if (st_chk.state == BB_STATE_MONITORING) {
                int re_rc = init_core_for_topology(desired_trig, desired_active);
                if (re_rc == BB_OK) {
                    uint32_t win = (desired_active == 1U) ? (BB_PRE_COUNT / 2U) : BB_PRE_COUNT;
                    last_diag_accepted = 0ULL;
                    status_dirty = true;
                    ESP_LOGW(TAG, "IMU topology changed (MPU=%d, BMI=%d) — trig=SENSOR_%d, window=%lu+%lu",
                             (int)mpu_live, (int)bmi_live, (int)desired_trig,
                             (unsigned long)win, (unsigned long)win);
                } else {
                    ESP_LOGE(TAG, "Core topology re-init failed (%d)", re_rc);
                }
            }
        }

        /* 5. Non-blocking handoff when a frozen event is ready. */
        bb_job_t job;
        if (bb_take_event(&s_core, &job) == BB_OK) {
            if (s_sd_ok && s_next_event_id >= 1UL && s_next_event_id <= BB_STORAGE_MAX_EVENT_ID) {
                uint32_t flags = (s_trigger_sensor == BB_SENSOR_0)
                                 ? (uint32_t)BB_EVENT_FLAG_TRIG_I2C
                                 : (uint32_t)BB_EVENT_FLAG_TRIG_SPI;
                bb_write_req_t req = {
                    .job = job,
                    .event_id = s_next_event_id,
                    .trig_flags = flags
                };
                if (xQueueSend(ctx->q_write_req, &req, 0) != pdTRUE) {
                    int comp_rc = bb_complete(&s_core, job.token, BB_COMPLETE_FAIL);
                    if (comp_rc != BB_OK) {
                        ESP_LOGE(TAG, "bb_complete(queue-full) failed (%d)", comp_rc);
                    }
                }
            } else {
                int comp_rc = bb_complete(&s_core, job.token, BB_COMPLETE_FAIL);
                if (comp_rc != BB_OK) {
                    ESP_LOGE(TAG, "bb_complete(no-sd) failed (%d)", comp_rc);
                }
            }
            status_dirty = true;
        }

        /* 6. Push coherent status snapshot to SoftAP + OLED at 2 Hz (or immediately on change). */
        if (status_dirty || (now_us - last_ui_push_us) >= BB_UI_PUSH_PERIOD_US) {
            last_ui_push_us = now_us;
            status_dirty = false;
            bb_status_t st = bb_status(&s_core);
            bool sd_live = s_sd_ok && (bb_storage_get_status() == BB_STORAGE_STATUS_READY);
            push_interface_status(&st, sd_live, mpu_live, bmi_live);
        }

        /* 7. Periodic 10 s FreeRTOS resource & timing telemetry. */
        if ((now_us - last_diag_us) >= BB_DIAG_PERIOD_US) {
            int64_t elapsed_ms = (now_us - last_diag_us) / 1000LL;
            last_diag_us = now_us;

            bb_status_t st = bb_status(&s_core);
            uint64_t delta_samples = (st.accepted_samples >= last_diag_accepted)
                                     ? (st.accepted_samples - last_diag_accepted)
                                     : st.accepted_samples;
            last_diag_accepted = st.accepted_samples;
            uint32_t rate_hz = (elapsed_ms > 0) ? (uint32_t)((delta_samples * 1000ULL) / (uint64_t)elapsed_ms) : 0U;

            uint32_t m_err  = __atomic_load_n(&ctx->mpu_err_cnt,  __ATOMIC_RELAXED);
            uint32_t m_drop = __atomic_load_n(&ctx->mpu_drop_cnt, __ATOMIC_RELAXED);
            uint32_t b_err  = __atomic_load_n(&ctx->bmi_err_cnt,  __ATOMIC_RELAXED);
            uint32_t b_drop = __atomic_load_n(&ctx->bmi_drop_cnt, __ATOMIC_RELAXED);
            uint32_t wr_ms  = __atomic_load_n(&ctx->last_write_ms, __ATOMIC_RELAXED);

            ESP_LOGI(TAG,
                     "[RTOS] %lu rec/s rej=%llu evt=%lu | min_int_heap=%u B | "
                     "err(M=%lu,B=%lu) drop(M=%lu,B=%lu) sd=%lums | "
                     "HWM(B) core=%lu mpu=%lu bmi=%lu wrt=%lu ui=%lu",
                     (unsigned long)rate_hz,
                     (unsigned long long)st.rejected_samples,
                     (unsigned long)s_stored_event_count,
                     (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned long)m_err, (unsigned long)b_err,
                     (unsigned long)m_drop, (unsigned long)b_drop,
                     (unsigned long)wr_ms,
                     (unsigned long)task_hwm_bytes(s_h_core),
                     (unsigned long)task_hwm_bytes(s_h_mpu),
                     (unsigned long)task_hwm_bytes(s_h_bmi),
                     (unsigned long)task_hwm_bytes(s_h_writer),
                     (unsigned long)bb_interface_get_ui_stack_hwm_bytes());
        }
    }
}

void app_main(void)
{
    if (BB_BOOT_LOG_DELAY_MS > 0U) {
        vTaskDelay(pdMS_TO_TICKS(BB_BOOT_LOG_DELAY_MS));
    }

    ESP_LOGI(TAG, "ESP32-S3 Motion Event Black Box starting (5s+5s PSRAM, 5-task FreeRTOS)...");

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

    /* 1. Start SoftAP, HTTP portal, and 128x32 OLED first so fault status is always reachable. */
#if BB_ENABLE_OLED
    bb_interface_set_oled_i2c(BB_OLED_I2C_PORT, BB_OLED_PIN_SDA, BB_OLED_PIN_SCL, BB_OLED_I2C_ADDR);
#endif
    esp_err_t err = bb_interface_init();
    if (err == ESP_OK) {
        err = bb_interface_start();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Interface startup failed (%s)", esp_err_to_name(err));
    }

    /* 2. Mount microSD on SPI2_HOST (SPI pull-ups are configured inside storage HAL). */
    {
        bb_storage_config_t sd_cfg = BB_STORAGE_CONFIG_DEFAULT();
        sd_cfg.host_id        = BB_SD_SPI_HOST;
        sd_cfg.gpio_mosi      = BB_SD_PIN_MOSI;
        sd_cfg.gpio_miso      = BB_SD_PIN_MISO;
        sd_cfg.gpio_sclk      = BB_SD_PIN_SCLK;
        sd_cfg.gpio_cs        = BB_SD_PIN_CS;
        sd_cfg.max_open_files = BB_SD_MAX_OPEN_FILES;
        sd_cfg.max_freq_khz   = BB_SD_MAX_FREQ_KHZ;

        if (bb_storage_init(&sd_cfg) == ESP_OK) {
            if (bb_storage_self_test() == ESP_OK) {
                s_sd_ok = true;
                discover_boot_events();
                ESP_LOGI(TAG, "microSD ready; stored=%lu, next event_id=%lu",
                         (unsigned long)s_stored_event_count, (unsigned long)s_next_event_id);
            } else {
                ESP_LOGE(TAG, "microSD self-test failed — unmounting");
                (void)bb_storage_deinit();
            }
        } else {
            ESP_LOGE(TAG, "microSD init failed (status=%s)",
                     bb_storage_status_to_str(bb_storage_get_status()));
        }
    }

    /* 3. Initialize MPU6050 on I2C_NUM_0. */
    {
        bb_mpu6050_config_t mpu_cfg = BB_MPU6050_CONFIG_DEFAULT();
        mpu_cfg.i2c_port     = BB_MPU_I2C_PORT;
        mpu_cfg.sda_io_num   = BB_MPU_PIN_SDA;
        mpu_cfg.scl_io_num   = BB_MPU_PIN_SCL;
        mpu_cfg.dev_addr     = BB_MPU_I2C_ADDR;
        mpu_cfg.scl_speed_hz = BB_MPU_SCL_HZ;

        if (bb_mpu6050_init(&mpu_cfg) == ESP_OK) {
            if (bb_mpu6050_self_test() == ESP_OK) {
                s_mpu_ok = true;
                bb_mpu6050_sample_t s = {0};
                if (bb_mpu6050_read_sample(&s) == ESP_OK) {
                    ESP_LOGI(TAG, "MPU6050 boot: a=(%ld,%ld,%ld)mg g=(%ld,%ld,%ld)mdps",
                             (long)s.accel_x_mg, (long)s.accel_y_mg, (long)s.accel_z_mg,
                             (long)s.gyro_x_mdps, (long)s.gyro_y_mdps, (long)s.gyro_z_mdps);
                }
            } else {
                ESP_LOGE(TAG, "MPU6050 self-test failed — deinitializing");
                (void)bb_mpu6050_deinit();
            }
        } else {
            ESP_LOGE(TAG, "MPU6050 init failed");
        }
    }

    /* 4. Initialize BMI160 on SPI3_HOST. */
    {
        bb_bmi160_config_t bmi_cfg = BB_BMI160_CONFIG_DEFAULT();
        bmi_cfg.host_id        = BB_BMI160_SPI_HOST;
        bmi_cfg.mosi_io_num    = BB_BMI160_PIN_MOSI;
        bmi_cfg.miso_io_num    = BB_BMI160_PIN_MISO;
        bmi_cfg.sclk_io_num    = BB_BMI160_PIN_SCLK;
        bmi_cfg.cs_io_num      = BB_BMI160_PIN_CS;
        bmi_cfg.clock_speed_hz = BB_BMI160_CLK_HZ;

        if (bb_bmi160_init(&bmi_cfg) == ESP_OK) {
            if (bb_bmi160_self_test() == ESP_OK) {
                s_bmi160_ok = true;
                bb_bmi160_sample_t s = {0};
                if (bb_bmi160_read_sample(&s) == ESP_OK) {
                    ESP_LOGI(TAG, "BMI160 boot: a=(%ld,%ld,%ld)mg",
                             (long)s.accel_x_mg, (long)s.accel_y_mg, (long)s.accel_z_mg);
                }
            } else {
                ESP_LOGE(TAG, "BMI160 self-test failed — deinitializing");
                (void)bb_bmi160_deinit();
            }
        } else {
            ESP_LOGE(TAG, "BMI160 init failed");
        }
    }

    /* 5. Initialize single-owner blackbox_core with single-IMU trigger fallback and window sizing. */
    uint8_t init_active = (uint8_t)((s_mpu_ok ? 1U : 0U) + (s_bmi160_ok ? 1U : 0U));
    bb_core_sensor_id_t init_trig = (!s_mpu_ok && s_bmi160_ok) ? BB_SENSOR_1 : BB_SENSOR_0;
    if (init_trig == BB_SENSOR_1) {
        ESP_LOGW(TAG, "MPU6050 offline — using BMI160 (BB_SENSOR_1) as trigger source");
    }

    if (init_core_for_topology(init_trig, init_active) != BB_OK) {
        ESP_LOGE(TAG, "bb_core_init failed — halting task startup");
        push_interface_status(NULL, false, s_mpu_ok, s_bmi160_ok);
        return;
    }

    /* 6. Create static FreeRTOS queues and spawn the 5-owner dual-core task architecture. */
    memset(&s_task_ctx, 0, sizeof(s_task_ctx));
    s_task_ctx.q_samples = xQueueCreateStatic(
        BB_SAMPLE_QUEUE_DEPTH, sizeof(bb_sample_t), s_q_samples_mem, &s_q_samples_cb);
    s_task_ctx.q_write_req = xQueueCreateStatic(
        1U, sizeof(bb_write_req_t), s_q_req_mem, &s_q_req_cb);
    s_task_ctx.q_write_done = xQueueCreateStatic(
        1U, sizeof(bb_write_done_t), s_q_done_mem, &s_q_done_cb);

    if (s_task_ctx.q_samples == NULL || s_task_ctx.q_write_req == NULL || s_task_ctx.q_write_done == NULL) {
        ESP_LOGE(TAG, "Static queue creation failed");
        push_interface_status(NULL, false, s_mpu_ok, s_bmi160_ok);
        return;
    }

    BaseType_t ok_w = xTaskCreatePinnedToCore(
        app_storage_task, "storage_writer",
        BB_WRITER_TASK_STACK, &s_task_ctx, BB_WRITER_TASK_PRIO, &s_h_writer, BB_WRITER_TASK_CORE);
    BaseType_t ok_c = xTaskCreatePinnedToCore(
        core_fsm_task, "core_fsm_task",
        BB_CORE_TASK_STACK, &s_task_ctx, BB_CORE_TASK_PRIO, &s_h_core, BB_CORE_TASK_CORE);
    BaseType_t ok_b = pdPASS;
    BaseType_t ok_m = pdPASS;

    if (s_bmi160_ok) {
        ok_b = xTaskCreatePinnedToCore(
            app_bmi_task, "bmi_acq_task",
            BB_BMI_TASK_STACK, &s_task_ctx, BB_BMI_TASK_PRIO, &s_h_bmi, BB_BMI_TASK_CORE);
    }
    if (s_mpu_ok) {
        ok_m = xTaskCreatePinnedToCore(
            app_mpu_task, "mpu_acq_task",
            BB_MPU_TASK_STACK, &s_task_ctx, BB_MPU_TASK_PRIO, &s_h_mpu, BB_MPU_TASK_CORE);
    }

    if (ok_w != pdPASS || ok_c != pdPASS || ok_b != pdPASS || ok_m != pdPASS) {
        ESP_LOGE(TAG, "FreeRTOS task creation failed");
        push_interface_status(NULL, false, s_mpu_ok, s_bmi160_ok);
        return;
    }

    uint32_t win = (s_active_imus == 1U) ? (BB_PRE_COUNT / 2U) : BB_PRE_COUNT;
    ESP_LOGI(TAG, "System tasks running (MPU=%d, BMI160=%d, SD=%d, trig=SENSOR_%d, window=%lu+%lu)",
             (int)s_mpu_ok, (int)s_bmi160_ok, (int)s_sd_ok, (int)s_trigger_sensor,
             (unsigned long)win, (unsigned long)win);
}
