/*
 * SPDX-FileCopyrightText: 2026 Embedded Event Black Box Team (UNPAD)
 * SPDX-License-Identifier: MIT
 *
 * blackbox_storage: FAT32 microSD CSV v1 event storage and reader-lease API (SDSPI).
 */

#ifndef BLACKBOX_STORAGE_H
#define BLACKBOX_STORAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef BB_STORAGE_HOST_TEST
#include "esp_err.h"
#include "driver/gpio.h"
#include "driver/spi_common.h"
#include "driver/sdspi_host.h"
#else
/* Minimal ESP-IDF type and error shims for host unit tests. */
typedef int esp_err_t;
typedef int gpio_num_t;
typedef int spi_host_device_t;

#define ESP_OK                    0
#define ESP_FAIL                 -1
#define ESP_ERR_NO_MEM            0x101
#define ESP_ERR_INVALID_ARG       0x102
#define ESP_ERR_INVALID_STATE     0x103
#define ESP_ERR_INVALID_SIZE      0x104
#define ESP_ERR_NOT_FOUND         0x105
#define ESP_ERR_NOT_SUPPORTED     0x106
#define ESP_ERR_TIMEOUT           0x107
#define ESP_ERR_INVALID_CRC       0x109

#define GPIO_NUM_NC              (-1)
#define SPI1_HOST                 0
#define SPI2_HOST                 1
#define SPI3_HOST                 2
#define SPI_HOST_MAX              3
#define SDSPI_DEFAULT_HOST        SPI2_HOST
#define SDMMC_FREQ_DEFAULT        20000
#endif /* BB_STORAGE_HOST_TEST */

#ifdef __cplusplus
extern "C" {
#endif

#define BB_STORAGE_FORMAT_VERSION       1U          /**< CSV event format version */
#define BB_STORAGE_DEFAULT_MOUNT_POINT  "/sdcard"   /**< Default FATFS VFS mount point */
#define BB_STORAGE_MAX_MOUNT_PATH_LEN   31U         /**< Max mount path length (13 on ESP-IDF) */
#define BB_STORAGE_MAX_FILENAME_LEN     16U         /**< 8.3 filename buffer size ("E0000001.CSV") */
#define BB_STORAGE_MAX_PATH_LEN         64U         /**< Full path buffer size */
#define BB_STORAGE_MAX_SAMPLES          2048U       /**< Max samples per event record */
#define BB_STORAGE_MAX_EVENT_ID         0x0FFFFFFFUL /**< Max 28-bit event ID (7 hex digits) */
#define BB_STORAGE_MAX_READER_SLOTS     15U         /**< Max concurrent reader slots */

/** Operational state of blackbox_storage. */
typedef enum {
    BB_STORAGE_STATUS_UNINITIALIZED = 0, /**< Not initialized or already unmounted */
    BB_STORAGE_STATUS_READY         = 1, /**< Mounted and ready for writes */
    BB_STORAGE_STATUS_MOUNT_FAILED  = 2, /**< SPI init or FATFS mount failed */
    BB_STORAGE_STATUS_WRITE_ERROR   = 3, /**< Last write, flush, fsync, or rename failed */
    BB_STORAGE_STATUS_FULL          = 4  /**< microSD has insufficient free space */
} bb_storage_status_t;

/** Sensor source identifier stored in CSV rows. */
typedef enum {
    BB_SENSOR_NONE        = 0,
    BB_SENSOR_MPU6050_I2C = 1, /**< MPU6050 6-axis IMU on I2C0 */
    BB_SENSOR_ADXL345_SPI = 2, /**< Compatibility alias for SPI IMU (ID 2) */
    BB_SENSOR_BMI160_SPI  = 2  /**< BMI160 IMU on SPI3 */
} bb_sensor_id_t;

/** Event trigger context bitmask. */
typedef enum {
    BB_EVENT_FLAG_NONE            = 0U,
    BB_EVENT_FLAG_TRIG_I2C        = (1U << 0), /**< Triggered by MPU6050 (I2C0) */
    BB_EVENT_FLAG_TRIG_SPI        = (1U << 1), /**< Triggered by BMI160 (SPI3) */
    BB_EVENT_FLAG_CROSS_CONFIRMED = (1U << 2), /**< Confirmed by both IMUs */
    BB_EVENT_FLAG_SIMULATED       = (1U << 7)  /**< Synthetic self-test data */
} bb_event_flags_t;

/** SDSPI and FATFS configuration. format_if_mount_failed must stay false. */
typedef struct {
    const char       *mount_point;            /**< VFS path starting with '/' (<= 13 chars on ESP-IDF) */
    spi_host_device_t host_id;                /**< SPI2_HOST or SPI3_HOST */
    gpio_num_t        gpio_mosi;              /**< SPI MOSI pin (required if manage_spi_bus is true) */
    gpio_num_t        gpio_miso;              /**< SPI MISO pin (required if manage_spi_bus is true) */
    gpio_num_t        gpio_sclk;              /**< SPI SCLK pin (required if manage_spi_bus is true) */
    gpio_num_t        gpio_cs;                /**< microSD CS pin (required) */
    bool              manage_spi_bus;         /**< true: initialize/free SPI bus; false: external owner */
    bool              format_if_mount_failed; /**< Must be false; auto-format is rejected */
    int               max_open_files;         /**< Max simultaneous open files (1..16) */
    int               max_freq_khz;           /**< SDSPI clock in kHz (1..40000) */
} bb_storage_config_t;

/** Default configuration with GPIO_NUM_NC pins and format_if_mount_failed = false. */
#define BB_STORAGE_CONFIG_DEFAULT() { \
    .mount_point            = BB_STORAGE_DEFAULT_MOUNT_POINT, \
    .host_id                = SDSPI_DEFAULT_HOST, \
    .gpio_mosi              = GPIO_NUM_NC, \
    .gpio_miso              = GPIO_NUM_NC, \
    .gpio_sclk              = GPIO_NUM_NC, \
    .gpio_cs                = GPIO_NUM_NC, \
    .manage_spi_bus         = true, \
    .format_if_mount_failed = false, \
    .max_open_files         = 4, \
    .max_freq_khz           = SDMMC_FREQ_DEFAULT \
}

/** One motion sample serialized to CSV (accel in mg, gyro in mdps). */
typedef struct {
    uint64_t timestamp_us; /**< Monotonic timestamp in microseconds */
    int32_t  offset_ms;    /**< Offset relative to trigger in ms (<0 pre, 0 trigger, >0 post) */
    uint8_t  sensor_id;    /**< Sensor ID (bb_sensor_id_t) */
    int32_t  accel_x_mg;   /**< X acceleration in milli-g */
    int32_t  accel_y_mg;   /**< Y acceleration in milli-g */
    int32_t  accel_z_mg;   /**< Z acceleration in milli-g */
    int32_t  gyro_x_mdps;  /**< X angular rate in milli-deg/s (0 if accel-only) */
    int32_t  gyro_y_mdps;  /**< Y angular rate in milli-deg/s (0 if accel-only) */
    int32_t  gyro_z_mdps;  /**< Z angular rate in milli-deg/s (0 if accel-only) */
} bb_storage_sample_t;

/** Complete event snapshot written synchronously by bb_storage_write_event(). */
typedef struct {
    uint16_t                   format_version;       /**< Must equal BB_STORAGE_FORMAT_VERSION (1) */
    uint16_t                   sample_rate_hz;       /**< Nominal sensor rate in Hz */
    uint32_t                   event_id;             /**< Event ID (1..BB_STORAGE_MAX_EVENT_ID) */
    uint64_t                   trigger_timestamp_us; /**< Trigger timestamp in microseconds */
    uint32_t                   flags;                /**< Bitmask of bb_event_flags_t */
    size_t                     pre_event_samples;    /**< Pre-trigger sample count */
    size_t                     post_event_samples;   /**< Post-trigger sample count */
    size_t                     sample_count;         /**< Total samples (1..BB_STORAGE_MAX_SAMPLES) */
    const bb_storage_sample_t *samples;              /**< Caller-owned array of sample_count items */
} bb_event_record_t;

/** Storage counters and FAT capacity snapshot. */
typedef struct {
    bb_storage_status_t status;
    uint32_t            events_written;
    uint32_t            write_failures;
    uint32_t            last_event_id;
    size_t              last_write_bytes;
    esp_err_t           last_error;
    uint64_t            total_bytes;
    uint64_t            free_bytes;
} bb_storage_stats_t;

/** Opaque handle for an active completed-event reader lease. */
typedef struct bb_storage_event_reader_s bb_storage_event_reader_t;

/** Validate config, set SPI pull-ups, initialize owned SPI bus, and mount FATFS (no auto-format). */
esp_err_t bb_storage_init(const bb_storage_config_t *cfg);

/** Unmount FATFS and release owned SPI bus. Fails with ESP_ERR_INVALID_STATE while readers are open. */
esp_err_t bb_storage_deinit(void);

/** Read current storage status atomically without blocking on SD I/O. */
bb_storage_status_t bb_storage_get_status(void);

/** Return a status name string for status. */
const char *bb_storage_status_to_str(bb_storage_status_t status);

/** Copy write counters and FAT partition capacity into out_stats. */
esp_err_t bb_storage_get_stats(bb_storage_stats_t *out_stats);

/** Validate event header fields, sample bounds, and non-null pointers. */
esp_err_t bb_storage_validate_event(const bb_event_record_t *event);

/** Compute IEEE 802.3 CRC-32 over count samples (returns 0 if samples is NULL or count is 0). */
uint32_t bb_storage_compute_samples_crc32(const bb_storage_sample_t *samples, size_t count);

/** Format <mount>/E<7-HEX>.TMP and <mount>/E<7-HEX>.CSV paths for event_id. */
esp_err_t bb_storage_build_event_paths(const char *mount_point,
                                       uint32_t event_id,
                                       char *out_tmp_path,
                                       size_t tmp_size,
                                       char *out_final_path,
                                       size_t final_size);

/** Return true only for finalized 8.3 names matching E<7 uppercase hex>.CSV (non-zero ID). */
bool bb_storage_is_completed_event_filename(const char *filename);

/** Serialize event into CSV v1 text with CRC-32 footer inside out_buf. */
esp_err_t bb_storage_format_event_csv(const bb_event_record_t *event,
                                      char *out_buf,
                                      size_t buf_size,
                                      size_t *out_len);

/** Write event to .TMP, fflush/fsync/fclose, then rename to .CSV. Refuses to overwrite existing .CSV. */
esp_err_t bb_storage_write_event(const bb_event_record_t *event,
                                 char *out_final_path,
                                 size_t final_path_size);

/** Parse a finalized .CSV file and verify headers, row indices, count, and CRC-32. */
esp_err_t bb_storage_verify_event_file(const char *file_path,
                                       uint32_t expected_event_id,
                                       size_t expected_sample_count);

/** List up to max_files completed E*.CSV filenames in FAT order (pass NULL to count only). */
esp_err_t bb_storage_list_completed_events(char out_filenames[][BB_STORAGE_MAX_FILENAME_LEN],
                                           size_t max_files,
                                           size_t *out_count);

/** Scan all completed E*.CSV files without buffering names; output max ID and optional file count. */
esp_err_t bb_storage_find_max_event_id(uint32_t *out_max_id, size_t *out_event_count);

/** Run a write/verify/remove self-test using BBTEST00.TMP and BBTEST00.CSV. */
esp_err_t bb_storage_self_test(void);

/** Copy active mount point and configured max_open_files. */
esp_err_t bb_storage_get_runtime_info(char *out_mount_point,
                                      size_t mount_point_size,
                                      int *out_max_open_files);

/** Open a completed .CSV file under a reader lease (reserves 1 file slot for writer; mutex released). */
esp_err_t bb_storage_open_completed_event(const char *filename,
                                          bb_storage_event_reader_t **out_reader,
                                          uint64_t *out_file_size);

/** Read up to buf_size bytes from an open reader without holding the storage mutex. */
esp_err_t bb_storage_read_event_chunk(bb_storage_event_reader_t *reader,
                                      void *out_buf,
                                      size_t buf_size,
                                      size_t *out_bytes_read);

/** Close reader and release its lease slot. */
esp_err_t bb_storage_close_event_reader(bb_storage_event_reader_t *reader);

/** Return the count of currently open event readers. */
uint32_t bb_storage_get_active_reader_count(void);

#ifdef BB_STORAGE_HOST_TEST
/** Fault-injection controls for host unit tests only. */
typedef struct {
    bool     fail_mount;
    bool     fail_spi_bus;
    bool     fail_unmount;
    bool     fail_spi_bus_free;
    bool     fail_fopen;
    bool     fail_header_write;
    bool     fail_write_enospc;
    bool     fail_write_io;
    size_t   fail_after_samples;
    bool     fail_footer_write;
    bool     fail_fflush;
    bool     fail_fsync;
    bool     fail_fclose;
    bool     fail_rename;
    bool     fail_rename_enospc;
    uint64_t mock_total_bytes;
    uint64_t mock_free_bytes;
} bb_storage_test_faults_t;

typedef struct {
    uint32_t spi_bus_init_calls;
    uint32_t spi_bus_free_calls;
    uint32_t mount_calls;
    uint32_t unmount_calls;
} bb_storage_test_counters_t;

void bb_storage_test_set_faults(const bb_storage_test_faults_t *faults);
void bb_storage_test_reset_faults(void);
void bb_storage_test_get_counters(bb_storage_test_counters_t *out_counters);
#endif /* BB_STORAGE_HOST_TEST */

#ifdef __cplusplus
}
#endif

#endif /* BLACKBOX_STORAGE_H */
