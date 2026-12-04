# Team Ownership & Integration Plan

This project splits the firmware into 5 independent FreeRTOS tasks and ESP-IDF subsystems so each team member owns one task, one peripheral/module boundary, and clear offline build/test criteria.

## 1. Subsystem Ownership Matrix

| Member | Owned Scope | FreeRTOS Task & Schedule | ESP-IDF Subsystem |
|---|---|---|---|
| **Trialdy (Lead)** | `components/blackbox_core/`, `main/` | `core_fsm_task` (Core 1, Prio 10, event-driven `q_samples`, `<= 10 ms` tick) | `esp_timer`, `nvs_flash`, dual-core `app_main()` |
| **Dzikra** | `components/blackbox_imu_i2c/`, `main/app_mpu_task.c` | `mpu_acq_task` (Core 1, Prio 8, `100 Hz` via `xTaskDelayUntil`) | `driver/i2c_master.h` (`I2C_NUM_0`, `SDA=17, SCL=18, 0x68`) |
| **Abraham** | `components/blackbox_imu_spi/`, `main/app_bmi_task.c` | `bmi_acq_task` (Core 1, Prio 9, `100 Hz`, `+5 ms` offset) | `driver/spi_master.h` (`SPI3_HOST`, `CS=4..7`, `DMA_ATTR`) |
| **Aditya** | `components/blackbox_storage/`, `main/app_storage_task.c` | `storage_writer` (Core 0, Prio 6, event-driven `q_write_req`) | `sdspi_host` + `esp_vfs_fat` (`SPI2_HOST`, `CS=10..13`) |
| **Fakih** | `components/blackbox_interface/` | `httpd` (Core 0, Prio 5) + `ui_oled_task` (Core 0, Prio 2, `2 Hz`) | `esp_wifi` SoftAP, `esp_http_server`, `I2C_NUM_1` SSD1306 |

## 2. Parallel Development Rules

1. **Layer isolation:** Keep component changes inside `components/<module>/`. Components must not `#include "board_config.h"`; pass pins and settings via config structs from `main/main.c` using macros in [board_config.h](../main/board_config.h).
2. **Single monotonic clock:** `mpu_acq_task` and `bmi_acq_task` send raw samples to `q_samples`. `core_fsm_task` sets `timestamp_us = esp_timer_get_time()` on dequeue so `blackbox_core` never rejects out-of-order timestamps (`BB_ERR_STALE`).
3. **Memory and real-time safety:** Use static allocation (`DMA_ATTR` for SPI), keep stack buffers `<= 256 B`, avoid heap allocation inside loops, and check every `esp_err_t`.
4. **Offline merge gate:** Every branch (`feat/<member>-<module>`) must pass `idf.py build` on `esp32s3` with 0 project warnings and pass applicable host unit tests before merging into `main`.

## 3. Component Implementation Status

- [x] **Core & Integration (`blackbox_core/`, `main/`):** Single-owner FSM + modified `LwRB v3.3.0` (`3/3` normal + ASan/UBSan tests), `5s + 5s` Octal PSRAM buffers, boot/runtime IMU trigger fallback, streaming max `event_id` scan, and `10 s` RTOS HWM/heap telemetry.
- [x] **I2C IMU (`blackbox_imu_i2c/`, `main/app_mpu_task.c`):** `100 kHz` `MPU6050` driver (`WHO_AM_I` `0x68` / `0x70..0x75`, soft-reset, `10 ms` timeout) and Core 1 Prio 8 `100 Hz` producer task ([blackbox_imu_i2c.c](../components/blackbox_imu_i2c/blackbox_imu_i2c.c)).
- [x] **SPI IMU (`blackbox_imu_spi/`, `main/app_bmi_task.c`):** `2 MHz` Mode 0 `BMI160` driver (`DMA_ATTR`, `15 ms` ODR wake settle) and Core 1 Prio 9 `+5 ms` offset `100 Hz` producer task ([blackbox_imu_spi.c](../components/blackbox_imu_spi/blackbox_imu_spi.c)).
- [x] **Storage (`blackbox_storage/`, `main/app_storage_task.c`):** `SPI2_HOST` FAT32 `.TMP -> fsync -> .CSV` writer, IEEE 802.3 `CRC-32`, concurrent reader-lease API, and `11/11` host unit tests ([test_blackbox_storage_host.c](../components/blackbox_storage/tests/test_blackbox_storage_host.c)).
- [x] **Interface (`blackbox_interface/`):** Wi-Fi `SoftAP` (`192.168.4.1`), Core 0 pinned `httpd` with `1 KiB` reader-lease downloads, and `2 Hz` `128x32` SSD1306 OLED task on `I2C_NUM_1` ([blackbox_interface.c](../components/blackbox_interface/blackbox_interface.c)).

## 4. Verification Milestones

| Milestone | Scope | Status |
|---|---|---|
| **M1 — MicroSD Bring-Up (`test_sd`)** | Mount FAT32 `SC16G` on `SPI2_HOST` (`v474` `VCC=5V`) + `CRC-32` self-test | **DONE** |
| **M2 — 4-Bus Non-Conflict (`test_hw`)** | Run `SD (SPI2)` + `BMI160 (SPI3)` + `MPU6050 (I2C0)` + `OLED (I2C1)` concurrently | **DONE** (`0` errors) |
| **M3 — 5-Task Firmware Build & Host Tests** | All 5 tasks integrated, `idf.py build` (`0` warnings), `3/3` core + `11/11` storage tests | **DONE** |
| **M4 — End-to-End Capture & Wi-Fi Download** | Flash `main/`, trigger `E0000001.CSV`, reboot for `E0000002.CSV`, download via `192.168.4.1` | Pending HW run |
| **M5 — Fault Resilience & Resource Proof** | Test boot without SD, mid-run MPU unplug fallback, concurrent download during shock; record HWM/heap/latency logs | Pending HW run |
