# ESP32-S3 Motion Event Black Box

Dual-IMU motion event recorder for `ESP32-S3-WROOM-1-N16R8` (`16 MB` Flash, `8 MB` Octal PSRAM) built on ESP-IDF `v5.4` and FreeRTOS SMP (C11).

The firmware samples `MPU6050` (`I2C_NUM_0`, `100 Hz`) and `BMI160` (`SPI3_HOST`, `100 Hz`, `+5 ms` offset), captures `5s + 5s` (`2001` samples, `40 B` each) windows in Octal PSRAM, writes `CRC-32`-verified `.CSV` files to FAT32 microSD (`SPI2_HOST`), displays live state on a `128x32` OLED (`I2C_NUM_1`), and serves downloads over Wi-Fi `SoftAP` (`192.168.4.1`).

## Verification Status

| Component | Host Tests | ESP32-S3 Build | Hardware Status |
|---|---|---|---|
| `blackbox_core` (+ modified `LwRB v3.3.0`) | **PASS** (`3/3` normal + ASan/UBSan) | **PASS** | Integrated (`main/`) |
| `blackbox_storage` (CSV v1 + reader-lease) | **PASS** (`11/11`) | **PASS** | **PASS** (`test_sd` + `test_hw`, `SC16G`) |
| `blackbox_imu_i2c` (`MPU6050`, `WHO_AM_I` `0x68`/`0x70..0x75`) | N/A | **PASS** | **PASS** (`test_hw`, `0x75`, `0` errors) |
| `blackbox_imu_spi` (`BMI160`, `CHIP_ID=0xD1`) | N/A | **PASS** | **PASS** (`test_hw`, `0` errors) |
| `blackbox_interface` (`SoftAP` + HTTP + `128x32` OLED) | N/A | **PASS** | **OLED PASS** (`test_hw`, `0x3C`); E2E SoftAP ready |
| Integrated `main/` 5-Task Firmware | N/A | **PASS** (`920 KiB` / `2 MB`, `0` warnings) | Ready for E2E flash verification |

## Architecture Overview

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for task diagrams, concurrency contracts, and memory budgets.

- **Core 1 (Real-Time Acquisition & FSM):** Runs `core_fsm_task` (Prio 10), `bmi_acq_task` (Prio 9, `100 Hz`, `+5 ms` offset), and `mpu_acq_task` (Prio 8, `100 Hz`). Producer tasks send samples into static `q_samples` (`32 × 40 B`); `core_fsm_task` stamps monotonic `esp_timer_get_time()` and owns `blackbox_core` without mutexes.
- **Core 0 (Storage, Portal, OLED):** Runs `storage_writer` (Prio 6, `8 KiB` stack), pinned `httpd` (Prio 5, `8 KiB` stack), and `ui_oled_task` (Prio 2, `2 Hz`, `4 KiB` stack).
- **Non-Blocking Handoff:** Depth-1 static queues (`q_write_req`, `q_write_done`) pass a frozen `event_buf` lease across cores. `storage_writer` writes `.TMP`, runs `fflush` + `fsync` + `fclose`, renames to `.CSV`, and returns the completion token.
- **Fault Resilience:** Boot and runtime IMU fallback switches trigger ownership to `BMI160` and halves the window to `500 + 500` records (`~5s + 5s` at `100 rec/s`) if `MPU6050` goes offline.

## Components

| Path | Responsibility |
|---|---|
| `components/blackbox_core/` | Single-owner event FSM, record-safe `LwRB v3.3.0`, static `40 B` sample buffers, zero heap |
| `components/blackbox_storage/` | SDSPI/FATFS mount (`format_if_mount_failed=false`), atomic `.TMP` -> `.CSV`, `CRC-32`, streaming max-ID scan, reader-lease |
| `components/blackbox_imu_i2c/` | `MPU6050` I2C driver (`100 kHz`, soft-reset, `WHO_AM_I` `0x68` or `0x70..0x75`, `10 ms` timeout) |
| `components/blackbox_imu_spi/` | `BMI160` SPI Mode 0 driver (`SPI3_HOST`, `2 MHz`, `DMA_ATTR` buffers, `±16g`, `2048 LSB/g`) |
| `components/blackbox_interface/` | Wi-Fi `SoftAP` (`BlackBox_ESP32S3` / `192.168.4.1`), Core 0 `httpd` `1 KiB` reader-lease download, `128x32` SSD1306 OLED (`I2C_NUM_1`) |
| `main/` | Dual-core task orchestration, runtime IMU fallback, `board_config.h` pinout and timing macros |

## Hardware Wiring & Power

> **Power Warning:** Power `MPU6050`, `BMI160`, and `SSD1306` OLED from **3.3V**. Power the **`v474` microSD `VCC` pin from 5V** (its onboard `AMS1117-3.3` regulator drops out on 3.3V input); its SPI logic runs at 3.3V.

| Peripheral | Bus / Speed | Verified ESP32-S3 GPIOs (`main/board_config.h`) |
|---|---|---|
| `v474` microSD (FAT32) | `SPI2_HOST`, Mode 0, `4 MHz` | `CS=10`, `MOSI=11`, `SCLK=12`, `MISO=13` |
| `BMI160` IMU | `SPI3_HOST`, Mode 0, `2 MHz` | `CS=4`, `MOSI=5`, `SCLK=6`, `MISO=7` |
| `MPU6050` IMU (`0x68`) | `I2C_NUM_0`, `100 kHz` | `SDA=17`, `SCL=18` |
| `SSD1306` 128x32 OLED (`0x3C`) | `I2C_NUM_1`, `100 kHz` | `SDA=1`, `SCL=2` |

- **Board Requirement:** `ESP32-S3-WROOM-1-N16R8` (`16 MB` Flash, `8 MB` Octal PSRAM; `partitions.csv` allocates `2 MB` to `factory`).
- **FATFS Mode:** Strict 8.3 filenames (`CONFIG_FATFS_LFN_NONE=y`, `CONFIG_FATFS_FS_LOCK=16`).

## Quick Start

### 1. Build and Flash Firmware (ESP-IDF v5.4)
```bash
source ~/esp/esp-idf/export.sh
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

### 2. Run `blackbox_core` Host Tests (Normal + ASan/UBSan)
```bash
cmake -S components/blackbox_core/tests -B /tmp/bb-core-normal -DCMAKE_BUILD_TYPE=Debug -DBB_ENABLE_SANITIZERS=OFF
cmake --build /tmp/bb-core-normal --parallel && ctest --test-dir /tmp/bb-core-normal --output-on-failure

cmake -S components/blackbox_core/tests -B /tmp/bb-core-asan -DCMAKE_BUILD_TYPE=Debug -DBB_ENABLE_SANITIZERS=ON
cmake --build /tmp/bb-core-asan --parallel && ctest --test-dir /tmp/bb-core-asan --output-on-failure
```

### 3. Run `blackbox_storage` Host Tests
```bash
gcc -std=c11 -Wall -Wextra -Werror -DBB_STORAGE_HOST_TEST -pthread \
  -Icomponents/blackbox_storage/include \
  components/blackbox_storage/blackbox_storage.c \
  components/blackbox_storage/tests/test_blackbox_storage_host.c \
  -o /tmp/test_bb_storage && /tmp/test_bb_storage && rm -rf build_test_sdcard
```

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — System diagrams, task schedule, memory budgets, and concurrency rules.
- [components/blackbox_core/README.md](components/blackbox_core/README.md) & [UPSTREAM.md](components/blackbox_core/UPSTREAM.md) — Core API and `LwRB v3.3.0` provenance.
- [components/blackbox_storage/README.md](components/blackbox_storage/README.md) — CSV v1 format, `CRC-32`, and reader-lease API.
