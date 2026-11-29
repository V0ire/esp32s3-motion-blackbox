# ESP32-S3 Motion Event Black Box

ESP32-S3 motion event recorder built on ESP-IDF v5.4 and FreeRTOS. It samples an I2C IMU (`MPU6050`) and an SPI accelerometer (`ADXL345`) at 100 Hz, captures finite pre/post-trigger windows in SRAM, writes CRC-32-verified CSV files to FAT32 microSD, and serves finalized records over Wi-Fi `SoftAP`.

## Verification Status

| Component | Host Tested | Firmware Linked (`esp32s3`) | Hardware Verified |
|---|---|---|---|
| `blackbox_core` (+ modified `LwRB v3.3.0`) | **PASS** (`3/3` normal + ASan/UBSan) | **PASS** | **NO** (`UNVERIFIED ON HW`) |
| `blackbox_storage` (CSV v1 + Phase 11 reader-lease) | **PASS** (`9/9`) | **PASS** | **NO** (`UNVERIFIED ON HW`) |
| `blackbox_imu_i2c` (`MPU6050`) | N/A | **PASS** | **NO** (`UNVERIFIED ON HW`) |
| `blackbox_imu_spi` (`ADXL345`) | N/A | **PASS** | **NO** (`UNVERIFIED ON HW`) |
| `blackbox_interface` (`SoftAP` + HTTP + LED) | N/A | **PASS** | **NO** (`UNVERIFIED ON HW`) |
| Integrated `main/` FreeRTOS Application | N/A | **PASS** | **NO** (`GPIO_NUM_NC` safe defaults) |

## Architecture Overview

See [docs/INTEGRATION_HANDOFF.md](docs/INTEGRATION_HANDOFF.md) for Mermaid task, state-machine, and sequence diagrams.

- **Core 1 (Real-Time Capture):** Runs `capture_core_task` (Priority 10, `100 Hz` via `xTaskDelayUntil()`). Reads `MPU6050` and `ADXL345` and owns `blackbox_core` exclusively (no `mutex`, static `LwRB` ring buffer and `event_buf`).
- **Core 0 (Storage, Network, UI):** Runs `storage_writer_task` (Priority 6, 8 KiB stack), ESP-IDF `SoftAP`/`httpd` (Priority 5, 8 KiB stack), and `ui_task` (Priority 2, 4 KiB stack).
- **Zero-Blocking Handoff:** Two depth-1 FreeRTOS queues (`q_write_req`, `q_write_done`) pass frozen event metadata between cores. `event_buf` remains immutable until Core 0 finishes `.TMP` -> `fflush`/`fsync`/`fclose` -> rename `.CSV` and returns completion.

## Team & Component Ownership

| Member | Component | Core Technical Scope |
|---|---|---|
| **Trialdy** | `components/blackbox_core/` + `main/` | Single-owner event FSM, record-safe `LwRB v3.3.0` (`lwrb_overwrite_records`), dual-core FreeRTOS orchestration |
| **Aditya** | `components/blackbox_storage/` | SDSPI/FATFS mount (`format_if_mount_failed=false`), atomic `.TMP` -> `.CSV`, IEEE 802.3 `CRC-32`, static `mutex`, Phase 11 reader-lease |
| **Dzikra** | `components/blackbox_imu_i2c/` | `MPU6050` 14-byte burst driver (`driver/i2c_master.h`), 35 ms wake-up, strict `WHO_AM_I == 0x68`, `<= 10 ms` timeout |
| **Abraham** | `components/blackbox_imu_spi/` | `ADXL345` SPI Mode 3 driver (`SPI3_HOST`), `DMA_ATTR` static transfer buffers, `DEVID == 0xE5`, Full-Res `±16g` |
| **Fakih** | `components/blackbox_interface/` | Wi-Fi `SoftAP` (`BlackBox_ESP32S3` / `192.168.4.1`), chunked 1 KiB reader-lease HTTP download, `portMUX_TYPE` status, LED / gated OLED |

## Hardware & Bus Topology

- **Logic Level:** Strict **3.3V** on all sensors, microSD module, and display.
- **Split SPI:** `SPI2_HOST` owns `microSD` (Mode 0, `max_transfer_sz=4000`); `SPI3_HOST` owns `ADXL345` (Mode 3, `2 MHz`).
- **I2C Isolation:** `I2C_NUM_0` owns `MPU6050` (`0x68`, `400 kHz`). Place optional `SSD1306` OLED (`0x3C`, gated by `BB_ENABLE_OLED` in `main/board_config.h`) on `I2C_NUM_1` to avoid bus contention with 100 Hz sampling.
- **Pinout:** All GPIO defines in `main/board_config.h` default to `GPIO_NUM_NC` (`TBD`) until physical board inspection. Avoid ESP32-S3 strapping (`0, 3, 45, 46`), USB-JTAG (`19, 20`), invalid (`22..25`), Flash (`26..32`), and Octal PSRAM (`33..37`) pins.
- **Flash Requirement:** Board must have **`>= 4 MB` Flash** (`partitions.csv` allocates `2 MB` to `factory`).

## Quick Start

### 1. Build & Flash Firmware (ESP-IDF v5.4)
```bash
source ~/esp/esp-idf/export.sh
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

### 2. Run `blackbox_core` Host Tests (Normal + ASan/UBSan)
```bash
cmake -S components/blackbox_core/tests -B /tmp/bb-core-normal -DCMAKE_BUILD_TYPE=Debug -DBB_ENABLE_SANITIZERS=OFF
cmake --build /tmp/bb-core-normal --parallel
ctest --test-dir /tmp/bb-core-normal --output-on-failure

cmake -S components/blackbox_core/tests -B /tmp/bb-core-asan -DCMAKE_BUILD_TYPE=Debug -DBB_ENABLE_SANITIZERS=ON
cmake --build /tmp/bb-core-asan --parallel
ctest --test-dir /tmp/bb-core-asan --output-on-failure
```

### 3. Run `blackbox_storage` Host Tests
```bash
gcc -std=c11 -Wall -Wextra -Werror -DBB_STORAGE_HOST_TEST -pthread \
  -Icomponents/blackbox_storage/include \
  components/blackbox_storage/blackbox_storage.c \
  components/blackbox_storage/tests/test_blackbox_storage_host.c \
  -o /tmp/test_bb_storage && /tmp/test_bb_storage
```

## Documentation Index

- [docs/INTEGRATION_HANDOFF.md](docs/INTEGRATION_HANDOFF.md) — Architecture diagrams, data contracts, RTOS/Flash budgets, and 7-day plan.
- [components/blackbox_core/README.md](components/blackbox_core/README.md) & [UPSTREAM.md](components/blackbox_core/UPSTREAM.md) — Core API and `LwRB v3.3.0` modification provenance.
- [components/blackbox_storage/README.md](components/blackbox_storage/README.md) — CSV v1 format, `CRC-32`, and Phase 11 reader-lease contract.
