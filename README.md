# ESP32-S3 Motion Event Black Box

ESP32-S3 motion event recorder built on ESP-IDF v5.4 and FreeRTOS. It samples an I2C IMU (`MPU6050`) and an SPI IMU (`BMI160`) at 100 Hz, captures finite pre/post-trigger windows in SRAM, writes CRC-32-verified CSV files to FAT32 microSD, and serves finalized records over Wi-Fi `SoftAP`.

## Verification Status

| Component | Host Tested | Firmware Linked (`esp32s3`) | Hardware Verified |
|---|---|---|---|
| `blackbox_core` (+ modified `LwRB v3.3.0`) | **PASS** (`3/3` normal + ASan/UBSan) | **PASS** | **NO** (`UNVERIFIED ON HW`) |
| `blackbox_storage` (CSV v1 + reader-lease) | **PASS** (`9/9`) | **PASS** | **NO** (`UNVERIFIED ON HW`) |
| `blackbox_imu_i2c` (`MPU6050`) | N/A | **PASS** | **NO** (`UNVERIFIED ON HW`) |
| `blackbox_imu_spi` (`BMI160`) | N/A | **PASS** | **NO** (`UNVERIFIED ON HW`) |
| `blackbox_interface` (`SoftAP` + HTTP + LED) | N/A | **PASS** | **NO** (`UNVERIFIED ON HW`) |
| Integrated `main/` FreeRTOS Application | N/A | **PASS** (`791 KB` / `2 MB` app) | **NO** (`GPIO_NUM_NC` defaults) |

## Architecture Overview

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for task, state-machine, and sequence diagrams plus data/RTOS contracts.

- **Core 1 (Real-Time Capture):** Runs `capture_core_task` (Priority 10, `100 Hz` via `xTaskDelayUntil()`). Reads `MPU6050` and `BMI160` and owns `blackbox_core` exclusively (zero `mutex`, static `LwRB` ring buffer and `event_buf`).
- **Core 0 (Storage, Network, UI):** Runs `storage_writer_task` (Priority 6, 8 KiB stack), ESP-IDF `SoftAP`/`httpd` (Priority 5, 8 KiB stack), and `ui_task` (Priority 2, 4 KiB stack).
- **Zero-Blocking Handoff:** Two depth-1 FreeRTOS queues (`q_write_req`, `q_write_done`) pass frozen event metadata between cores. `event_buf` stays immutable until Core 0 finishes `.TMP` -> `fflush`/`fsync`/`fclose` -> rename `.CSV` and returns completion.

## Modular Components

| Component | Technical Scope |
|---|---|
| `components/blackbox_core/` | Single-owner event FSM, record-safe `LwRB v3.3.0` (`lwrb_overwrite_records`), caller-owned static buffers, zero heap allocation |
| `components/blackbox_storage/` | SDSPI/FATFS mount (`format_if_mount_failed=false`), atomic `.TMP` -> `.CSV`, IEEE 802.3 `CRC-32`, static `mutex`, lock-free status, concurrent reader-lease |
| `components/blackbox_imu_i2c/` | `MPU6050` 14-byte burst driver (`driver/i2c_master.h`), 35 ms wake-up, strict `WHO_AM_I == 0x68`, `<= 10 ms` I2C timeout |
| `components/blackbox_imu_spi/` | `BMI160` SPI Mode 0 driver (`SPI3_HOST`), `DMA_ATTR` static transfer buffers, `0x7F` SPI-mode switch, `CHIP_ID == 0xD1`, `±16g` (`2048 LSB/g`) |
| `components/blackbox_interface/` | Wi-Fi `SoftAP` (`BlackBox_ESP32S3` / `192.168.4.1`), chunked 1 KiB reader-lease HTTP download, `portMUX_TYPE` status, LED / compile-time gated OLED |
| `main/` | Dual-core FreeRTOS orchestrator, boot `event_id` recovery scan, `board_config.h` pinout & capture policy |

## Hardware & Bus Topology

- **Logic Level:** Strict **3.3V** on all sensors, microSD module, and display.
- **Split SPI:** `SPI2_HOST` owns `microSD` (Mode 0, `max_transfer_sz=4000`); `SPI3_HOST` owns `BMI160` (Mode 0, `2 MHz`).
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

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — System diagrams, data/concurrency contracts, FreeRTOS schedule, Flash/RAM budgets, and bus topology.
- [components/blackbox_core/README.md](components/blackbox_core/README.md) & [UPSTREAM.md](components/blackbox_core/UPSTREAM.md) — Core API and `LwRB v3.3.0` modification provenance.
- [components/blackbox_storage/README.md](components/blackbox_storage/README.md) — CSV v1 format, `CRC-32`, and reader-lease contract.
