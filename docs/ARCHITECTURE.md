# System Architecture & Technical Reference

**Target:** ESP32-S3 · ESP-IDF `v5.4` (C11, FreeRTOS)  
**Scope:** Dual-IMU motion event recorder (`MPU6050` I2C, `BMI160` SPI, `microSD` SPI CSV v1 + CRC-32, Wi-Fi SoftAP/HTTP, LED / optional `SSD1306` OLED).

---

## 1. Architecture, State Machine & Runtime Flow

### 1.1 Dual-Core Task & Bus Ownership (`flowchart LR`)

*Shapes: `([HW])` hardware · `[Task/Module]` firmware · `[(Buffer/SD)]` memory/storage. Arrows: `==>` 100 Hz path · `-->` sync/bus · `-.->` queue/lock-free.*

```mermaid
flowchart LR
    MPU(["MPU6050 IMU\nI2C_NUM_0 (0x68)"])
    BMI(["BMI160 IMU\nSPI3_HOST Mode 0"])

    subgraph C1["ESP32-S3 Core 1: Hard Real-Time"]
        CAP["capture_core_task\nPrio 10 • 100 Hz\nIMUs + blackbox_core"]
        MEM[("Static SRAM\nLwRB + event_buf\nCore 1 Owned")]
    end

    subgraph C0["ESP32-S3 Core 0: Storage, Network & UI"]
        WRT["storage_writer_task\nPrio 6 • 8 KiB\nblackbox_storage"]
        HTTP["Wi-Fi + httpd\nPrio 5 • 8 KiB\nSoftAP 192.168.4.1"]
        UI["ui_task\nPrio 2 • 4 KiB\nblackbox_interface"]
    end

    SD[("microSD FAT32\nSPI2_HOST Mode 0")]
    OLED(["LED / SSD1306 OLED\nI2C1 pref. / I2C0 (0x3C)"])
    USER(["Phone / PC Browser\nSoftAP Client"])

    MPU ==>|"I2C_NUM_0"| CAP
    BMI ==>|"SPI3_HOST"| CAP
    CAP ==> MEM
    MEM -.->|"q_write_req (frozen)"| WRT
    WRT -.->|"q_write_done (token)"| CAP
    WRT -->|"SPI2_HOST"| SD
    CAP -.->|"Spinlock status"| UI
    CAP -.->|"Spinlock status"| HTTP
    WRT -.->|"Atomic status"| UI
    SD -.->|"Reader Lease (1 KiB)"| HTTP
    UI -->|"GPIO / I2C1 or I2C0 mutex"| OLED
    HTTP --> USER
```

### 1.2 System Lifecycle & Fault Recovery (`stateDiagram-v2`)

```mermaid
stateDiagram-v2
    [*] --> INIT : Boot app_main()
    INIT --> ARMED : SD + IMUs OK, bb_core_init() PASS
    INIT --> DEGRADED : SD mount or self_test FAIL

    state "DEGRADED (SD_ERR)" as DEGRADED

    ARMED --> TRIGGERED : accel >= high_mg for streak & armed
    TRIGGERED --> TRIGGERED : Retrigger -> suppressed_triggers++
    TRIGGERED --> COMMIT : post_count full OR max_post_us timeout

    COMMIT --> COMMIT : Retrigger -> suppressed_triggers++
    COMMIT --> ARMED : q_write_done OK -> bb_complete(OK) & rearm
    COMMIT --> DEGRADED : Write/fsync/ENOSPC FAIL -> bb_complete(FAIL)

    DEGRADED --> ARMED : SD recovery / re-init OK (SoftAP stays live)
```

*Mapping to `blackbox_core` (`bb_state_t`): `ARMED` = `BB_STATE_MONITORING`, `TRIGGERED` = `BB_STATE_POST_CAPTURE`, `COMMIT` = `BB_STATE_EVENT_READY` + `BB_STATE_EVENT_LEASED`.*

### 1.3 Trigger, Atomic Persistence & Concurrent HTTP Download (`sequenceDiagram`)

```mermaid
sequenceDiagram
    participant C1 as Core 1 capture_core_task
    participant Q as FreeRTOS Queues
    participant C0 as Core 0 storage_writer_task
    participant SD as blackbox_storage (FATFS)
    participant HTTP as Core 0 httpd (SoftAP)

    Note over C1: 100 Hz LwRB ring buffer active
    C1->>C1: Shock >= high_mg (streak met) -> copy pre_count to event_buf
    C1->>C1: Collect post_count (or max_post_us) -> bb_take_event() [EVENT_LEASED]
    C1->>Q: xQueueSend(q_write_req, job + event_id++, timeout=0)
    Note over C1: Returns to 100 Hz loop, event_buf stays immutable

    Q->>C0: xQueueReceive(q_write_req, portMAX_DELAY)
    C0->>SD: bb_storage_write_event() [takes static mutex]
    SD->>SD: Write E0000001.TMP + CRC-32 -> fflush + fsync + fclose -> rename .CSV
    SD-->>C0: esp_err_t (ESP_OK or error, unlinks .TMP on fail)
    C0->>Q: xQueueSend(q_write_done, token + BB_COMPLETE_OK/FAIL)
    C1->>Q: xQueueReceive(q_write_done, timeout=0) -> bb_complete() [MONITORING]

    Note over HTTP,SD: Safe Concurrent Phone Download (Anytime)
    HTTP->>SD: bb_storage_list_completed_events() [filters E*.CSV only]
    HTTP->>SD: bb_storage_open_completed_event(name) [checks is_completed_event_filename()]
    Note right of SD: Reserves reader slot under mutex, runs fopen()/size outside mutex
    loop 1 KiB chunks (NO Storage mutex held)
        HTTP->>SD: bb_storage_read_event_chunk(reader, buf, 1024)
    end
    HTTP->>SD: bb_storage_close_event_reader(reader) [always called on exit/disconnect]
```

---

## 2. Data & Interface Contracts

| Component / Header | Public Structs & Units | Error Contract | Ownership, Lifetime & Concurrency Rules |
|---|---|---|---|
| **IMU I2C** (`blackbox_imu_i2c.h`) | `bb_mpu6050_sample_t`: `int64_t timestamp_us`, `int32_t accel_{x,y,z}_mg`, `int32_t gyro_{x,y,z}_mdps`, `int16_t temp_c_x100` | `esp_err_t` (`ESP_OK`, `ESP_ERR_INVALID_ARG/STATE`, `ESP_ERR_NOT_FOUND` on `WHO_AM_I != 0x68`) | Called only from Core 1. `<= 10 ms` I2C timeout; 35 ms wake-up delay. Reject `timestamp_us < 0` before uint64 cast. |
| **IMU SPI** (`blackbox_imu_spi.h`) | `bb_bmi160_sample_t`: `int64_t timestamp_us`, `int32_t accel_{x,y,z}_mg` (`±16g`, `2048 LSB/g`, 100 Hz) | `esp_err_t` (`ESP_OK`, `ESP_ERR_NOT_FOUND` on `CHIP_ID != 0xD1`, `ESP_ERR_INVALID_RESPONSE` on `PMU_STATUS`) | Called only from Core 1. Dedicated `SPI3_HOST` Mode 0 with `DMA_ATTR` static transfer buffers and `0x7F` SPI-mode switch. |
| **Core** (`blackbox_core.h`) | `bb_sample_t`: `bb_core_sensor_id_t` (`BB_SENSOR_0/1`), `uint8_t valid`, `uint64_t timestamp_us`, `int32_t accel_mg[3]` (32 B). `bb_job_t`: immutable `samples`, `count`, `pre_count`, `trigger_index`, `trigger_timestamp_us`, `token`, `early_history`, `timed_out` | `bb_err_t` (`BB_OK`, `BB_ERR_ARG/STATE/STALE/TOKEN`); completion: `BB_COMPLETE_OK/FAIL` | **Single-owner on Core 1** (zero `mutex`). Uses `bb_core_init()` (avoids `libphy.a` `bb_init` collision). `event_buf` stays immutable until Core 1 calls `bb_complete()`. |
| **Storage** (`blackbox_storage.h`, CSV v1) | `bb_storage_sample_t`: `uint64_t timestamp_us`, `int32_t offset_ms`, `uint8_t sensor_id` (`1=MPU6050`, `2=BMI160`), `accel_{x,y,z}_mg`, `gyro_{x,y,z}_mdps`. `bb_event_record_t`: `format_version=1`, `event_id` (`1..0x0FFFFFFF`), `sample_count` (`1..2048`), IEEE 802.3 CRC-32 | `esp_err_t` (`ESP_OK`, `ESP_ERR_INVALID_ARG/STATE/SIZE`, `ESP_ERR_NO_MEM`, `ESP_ERR_INVALID_CRC`, `ESP_FAIL`) | Blocking write on Core 0 only. Static `mutex` serializes writes/list/verify/deinit. `bb_storage_get_status()` is lock-free (`__atomic_load_n`). `format_if_mount_failed` must remain `false`. |
| **Interface** (`blackbox_interface.h`) | `bb_interface_status_t`: `bb_sys_state_t` (`BOOT/IDLE/RECORDING/FAULT`), `imu_i2c_ok`, `imu_spi_ok`, `sd_ok`, `event_count`, `ap_active`, `connected_clients` | `esp_err_t` (`bb_interface_init`, `bb_interface_start`) | Status snapshot guarded by `portMUX_TYPE` spinlock (copy struct only; zero I/O inside critical section). |

**Implemented Integration Invariants (`main/main.c`):**
1. **Sensor ID mapping:** `BB_SENSOR_0` -> `BB_SENSOR_MPU6050_I2C (1)`, `BB_SENSOR_1` -> `BB_SENSOR_BMI160_SPI (2)`.
2. **Reboot `event_id` continuity:** `app_main()` scans existing `E*.CSV` files via `bb_storage_list_completed_events()` and starts `next_event_id = max_id + 1` so rebooted sessions never collide with finalized files.
3. **Writer gyro policy:** `bb_sample_t` retains 3-axis acceleration (32 B); `storage_writer_task` computes `offset_ms` and zero-fills `gyro_*_mdps`.
4. **FATFS/VFS HTTP concurrency:** HTTP handlers never call raw `opendir()`/`stat()`. Listing uses `bb_storage_list_completed_events()`; downloads validate `bb_storage_is_completed_event_filename()` and stream 1 KiB chunks via reader-lease (`open_completed_event` / `read_event_chunk` / `close_event_reader`) outside the Storage `mutex` with `CONFIG_FATFS_FS_LOCK=16`.

---

## 3. RTOS, Memory & Bus Budgets

### 3.1 FreeRTOS Task Schedule (`CONFIG_FREERTOS_HZ = 1000`, `MAIN_TASK_STACK = 6144 B`)

| Task | Core | Prio | Period / Trigger | Configured Stack (Target `>= 25%` HWM) | IPC / Sync Used |
|---|---|---|---|---|---|
| `capture_core` | **Core 1** | **10** | `100 Hz` (`10 ms` via `xTaskDelayUntil()`) | `4096 B` | Exclusive `blackbox_core`; non-blocking `q_write_req`/`q_write_done`; `portMUX_TYPE` status push (2 Hz) |
| `storage_writer` | **Core 0** | **6** | Event-driven (`xQueueReceive`, `portMAX_DELAY`) | `8192 B` | `q_write_req` / `q_write_done` (depth 1); `blackbox_storage` static `mutex` |
| `httpd` (ESP-IDF) | **Core 0** | **5** | HTTP requests (`GET /`, `/download`) | `8192 B` | `portMUX_TYPE` status read; reader-lease (1 KiB chunk buf) |
| `ui_task` | **Core 0** | **2** | `1 Hz` (`vTaskDelay`) | `4096 B` | `portMUX_TYPE` status read; lock-free `bb_storage_get_status()` |
| IDF System (`wifi`, `esp_timer`, `sys_evt`, `tiT`) | Core 0 / Any | `23 / 22 / 20 / 18` | Internal IDF | IDF defaults | Internal IDF (keep all app tasks below prio 18) |

### 3.2 Measured Build Footprint (`idf.py size`, ESP-IDF v5.4)

| Resource | Measured | Budget / Headroom |
|---|---|---|
| Application Binary (`esp32s3_motion_blackbox.bin`) | `791,344 B` (`772.8 KiB`) | `factory` partition = `2,097,152 B` (`2 MB`) -> **`62%` free** |
| Static Internal DIRAM (`.text` + `.data` + `.bss`) | `175,815 B` (`51.44%`; `.bss = 86,504 B`) | **`165,945 B` (`~162 KiB`) remaining** for runtime heap, Wi-Fi/lwIP, FatFs, and stacks |
| Static Capture Window (Default in `board_config.h`) | `2s + 2s` (`400 + 1 + 400 = 801` samples) | Scale toward `5s + 5s` (`2001 <= 2048` cap) only after measuring runtime `esp_get_minimum_free_heap_size()` on target HW |

### 3.3 Bus & GPIO Ownership (All Physical Pins `GPIO_NUM_NC` / `TBD` Until Board Verified)

| Bus / Peripheral | Owner | Mode / Clock | `board_config.h` Status |
|---|---|---|---|
| `SPI2_HOST` (`microSD`) | `blackbox_storage` (`manage_spi_bus=true`) | SPI Mode 0, `10 MHz` default (`4–20 MHz`), `max_transfer_sz=4000` | `GPIO_NUM_NC` (`TBD`) |
| `SPI3_HOST` (`BMI160`) | `blackbox_imu_spi` (`manage_spi_bus=true`) | SPI Mode 0, `2 MHz`, separate from `SPI2_HOST` | `GPIO_NUM_NC` (`TBD`) |
| `I2C_NUM_0` (`MPU6050`) | `blackbox_imu_i2c` | `400 kHz` (`driver/i2c_master.h`), addr `0x68` | `GPIO_NUM_NC` (`TBD`) |
| `I2C_NUM_1` *(preferred)* or shared `I2C_NUM_0` (`OLED`) | `blackbox_interface` (`BB_ENABLE_OLED=0`) | `400 kHz` (`driver/i2c_master.h`), addr `0x3C` | `GPIO_NUM_NC` (`TBD`) |
| Status LED | `blackbox_interface` | GPIO Output (strict **3.3V** logic everywhere) | `GPIO_NUM_NC` (`TBD`) |

> **I2C Bus Isolation:** Prefer placing the `SSD1306 OLED` on **`I2C_NUM_1`** (ESP32-S3 has 2 hardware I2C controllers) to eliminate bus contention with 100 Hz `MPU6050` on `I2C_NUM_0`. If GPIO limits force sharing `I2C_NUM_0`, share one `i2c_master_bus_handle_t` via `existing_bus` and bound each OLED `mutex` hold to **`< 4 ms`** (page-chunked updates) so Core 1 never misses its 10 ms period.

*Forbidden ESP32-S3 pins:* `0, 3, 45, 46` (strapping), `19, 20` (USB-JTAG), `22..25` (invalid), `26..32` (SPI Flash), `33..37` (Octal PSRAM if present).
