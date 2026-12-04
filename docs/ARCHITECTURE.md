# System Architecture & Technical Reference

**Target:** ESP32-S3 (`WROOM-1-N16R8`, `16 MB` Flash, `8 MB` Octal PSRAM) · ESP-IDF `v5.4` (C11, FreeRTOS SMP)  
**Scope:** Dual-IMU motion event recorder (`MPU6050` I2C0, `BMI160` SPI3, `v474` microSD SPI2 CSV v1 + CRC-32, Wi-Fi SoftAP/HTTP, `SSD1306` 128x32 OLED I2C1) structured as a **5-owner FreeRTOS + ESP-IDF task architecture**.

---

## 1. Architecture, State Machine & Runtime Flow

### 1.1 Dual-Core 5-Owner Task & Bus Ownership (`flowchart LR`)

*Shapes: `([HW])` hardware · `[Task/Module]` FreeRTOS task · `[(Buffer/SD)]` memory/storage. Arrows: `==>` 100 Hz real-time path · `-->` sync/bus · `-.->` queue/spinlock/atomic.*

```mermaid
flowchart LR
    MPU(["MPU6050 IMU\nI2C_NUM_0 0x68"])
    BMI(["BMI160 IMU\nSPI3_HOST Mode 0"])

    subgraph C1["ESP32-S3 Core 1: Hard Real-Time Acquisition & Core FSM"]
        MPUT["mpu_acq_task\nPrio 8 · 100 Hz · 0 ms phase\nDzikra: blackbox_imu_i2c"]
        BMIT["bmi_acq_task\nPrio 9 · 100 Hz · +5 ms phase\nAbraham: blackbox_imu_spi"]
        CORE["core_fsm_task\nPrio 10 · Event-Driven\nTrialdy: blackbox_core"]
        MEM[("Octal PSRAM\nLwRB + event_buf\nCore 1 Owned")]
    end

    subgraph C0["ESP32-S3 Core 0: Persistence, Network & Local UI"]
        WRT["storage_writer_task\nPrio 6 · Event-Driven\nAditya: blackbox_storage"]
        HTTP["Wi-Fi + httpd\nPrio 5 · 192.168.4.1\nFakih: blackbox_interface"]
        UI["ui_oled_task\nPrio 2 · 2 Hz\nFakih: blackbox_interface"]
    end

    SD[("microSD FAT32\nSPI2_HOST 4 MHz")]
    OLED(["SSD1306 128x32 OLED\nI2C_NUM_1 0x3C"])
    USER(["Phone / PC Browser\nSoftAP Client"])

    MPU ==>|"I2C_NUM_0"| MPUT
    BMI ==>|"SPI3_HOST DMA"| BMIT
    MPUT -.->|"q_samples (depth 32)"| CORE
    BMIT -.->|"q_samples (depth 32)"| CORE
    CORE ==> MEM
    MEM -.->|"q_write_req (depth 1)"| WRT
    WRT -.->|"q_write_done (token)"| CORE
    WRT -->|"SPI2_HOST"| SD
    CORE -.->|"portMUX spinlock"| UI
    CORE -.->|"portMUX spinlock"| HTTP
    WRT -.->|"C11 atomic status"| UI
    SD -.->|"Reader Lease (1 KiB)"| HTTP
    UI -->|"I2C_NUM_1"| OLED
    HTTP --> USER
```

### 1.2 System Lifecycle & Fault Recovery (`stateDiagram-v2`)

```mermaid
stateDiagram-v2
    [*] --> INIT : Boot app_main()
    INIT --> ARMED : SD + at least 1 IMU OK, bb_core_init() PASS
    INIT --> DEGRADED : SD mount or self_test FAIL (or both IMUs FAIL)

    state "DEGRADED (SD_ERR / IMU_ERR)" as DEGRADED

    ARMED --> TRIGGERED : accel >= high_mg for streak & armed
    TRIGGERED --> TRIGGERED : Retrigger -> suppressed_triggers++
    TRIGGERED --> COMMIT : post_count full OR max_post_us timeout

    COMMIT --> COMMIT : Retrigger -> suppressed_triggers++
    COMMIT --> ARMED : q_write_done OK -> bb_complete(OK) & rearm
    COMMIT --> DEGRADED : Write/fsync/ENOSPC FAIL -> bb_complete(FAIL)

    DEGRADED --> ARMED : SD recovery / re-init OK (SoftAP stays live)
```

*Mapping to `blackbox_core` (`bb_state_t`): `ARMED` = `BB_STATE_MONITORING`, `TRIGGERED` = `BB_STATE_POST_CAPTURE`, `COMMIT` = `BB_STATE_EVENT_READY` + `BB_STATE_EVENT_LEASED`.*

### 1.3 Phase-Staggered Acquisition, Single-Clock Ingest & Concurrent Download (`sequenceDiagram`)

```mermaid
sequenceDiagram
    participant MPU as Core 1 mpu_acq_task (Prio 8)
    participant BMI as Core 1 bmi_acq_task (Prio 9)
    participant CORE as Core 1 core_fsm_task (Prio 10)
    participant WRT as Core 0 storage_writer_task (Prio 6)
    participant HTTP as Core 0 httpd / ui_oled (Prio 5 / 2)

    Note over MPU,BMI: Phase-staggered 100 Hz (10 ms period, 5 ms offset)
    MPU->>CORE: T=0 ms: I2C0 burst -> xQueueSend(q_samples, timeout=0)
    Note over CORE: Prio 10 preempts immediately (<15 us), stamps monotonic owner clock -> bb_ingest()
    BMI->>CORE: T=5 ms: SPI3 DMA -> xQueueSend(q_samples, timeout=0)
    Note over CORE: Stamps owner clock -> bb_ingest() + bb_tick() (zero BB_ERR_STALE)

    Note over CORE: Shock >= high_mg (streak met) -> post_count or max_post_us -> bb_take_event()
    CORE->>WRT: xQueueSend(q_write_req, frozen event_buf + event_id++, timeout=0)
    Note over CORE: Returns immediately to q_samples; event_buf immutable until reply

    WRT->>WRT: Take static mutex -> write .TMP + CRC-32 -> fflush/fsync/fclose -> rename .CSV
    WRT->>CORE: xQueueSend(q_write_done, token + BB_COMPLETE_OK/FAIL)
    CORE->>CORE: Non-blocking xQueueReceive(q_write_done, 0) -> bb_complete() [MONITORING]

    Note over HTTP,WRT: Concurrent Phone Download & 2 Hz OLED (Core 0)
    HTTP->>WRT: bb_storage_open_completed_event() [reserves reader lease]
    loop 1 KiB chunks (NO Storage mutex held; CONFIG_FATFS_FS_LOCK=16)
        HTTP->>HTTP: bb_storage_read_event_chunk() -> httpd_resp_send_chunk()
    end
    HTTP->>WRT: bb_storage_close_event_reader() [always called on exit/disconnect]
```

---

## 2. Data, Timing & Concurrency Contracts

| Component / Owner | Public Structs & Units | Error Contract | Ownership, Lifetime & Concurrency Rules |
|---|---|---|---|
| **IMU I2C** (`blackbox_imu_i2c.h`, **Dzikra**) | `bb_mpu6050_sample_t`: `int64_t timestamp_us`, `accel_{x,y,z}_mg`, `gyro_{x,y,z}_mdps`, `temp_c_x100` | `esp_err_t` (`ESP_OK`, `ESP_ERR_INVALID_ARG/STATE`, `ESP_ERR_NOT_FOUND`) | Owns `mpu_acq_task` (Core 1, Prio 8, `100 Hz`, `0 ms` phase). `I2C_NUM_0` blocks on ISR semaphore (`<= 10 ms` timeout) so a disconnected MPU6050 **never** stalls `BMI160` (`SPI3`) or `core_fsm_task`. |
| **IMU SPI** (`blackbox_imu_spi.h`, **Abraham**) | `bb_bmi160_sample_t`: `int64_t timestamp_us`, `accel_{x,y,z}_mg` (`±16g`, `2048 LSB/g`, `100 Hz`) | `esp_err_t` (`ESP_OK`, `ESP_ERR_NOT_FOUND` on `CHIP_ID != 0xD1`, `ESP_ERR_INVALID_RESPONSE`) | Owns `bmi_acq_task` (Core 1, Prio 9, `100 Hz`, `+5 ms` phase). Dedicated `SPI3_HOST` Mode 0 with `DMA_ATTR` static buffers (`<= 0.3 ms` WCET). Waits 1 ODR (`~12 ms`) after wake so sample #0 is valid. |
| **Core** (`blackbox_core.h`, **Trialdy**) | `bb_sample_t` (`40 B` aligned), `bb_job_t` (immutable event slice + `token`), `bb_status_t` | `bb_err_t` (`BB_OK`, `BB_ERR_ARG/STATE/STALE/TOKEN`); `BB_COMPLETE_OK/FAIL` | Owns `core_fsm_task` (Core 1, Prio 10) and `q_samples` consumer. **Single-owner on Core 1 (zero mutexes, zero heap).** Single monotonic clock authority (`esp_timer_get_time()` at ingestion). |
| **Storage** (`blackbox_storage.h`, **Aditya**) | `bb_storage_sample_t`, `bb_event_record_t` (`v1`, `1..2048` samples, IEEE `CRC-32`) | `esp_err_t` (`ESP_OK`, `ESP_ERR_INVALID_*`, `ESP_ERR_NO_MEM`, `ESP_ERR_INVALID_CRC`, `ESP_FAIL`) | Owns `storage_writer_task` (Core 0, Prio 6). Static `mutex` serializes write/list/verify/deinit. `bb_storage_get_status()` is C11 lock-free atomic. `format_if_mount_failed` must stay `false`. |
| **Interface** (`blackbox_interface.h`, **Fakih**) | `bb_interface_status_t` (`BOOT/IDLE/RECORDING/FAULT`, `imu_i2c_ok`, `imu_spi_ok`, `sd_ok`, `event_count`, `ap_active`, `connected_clients`) | `esp_err_t` (`bb_interface_init`, `bb_interface_start`) | Owns `ui_oled_task` (Core 0, Prio 2, `2 Hz` on `I2C_NUM_1`) and `httpd` (Core 0, Prio 5). Status snapshot protected by `portMUX_TYPE` spinlock (struct copy only; zero I/O inside critical section). |

### Critical Real-Time Integration Invariants

1. **Single Monotonic Clock Authority (Prevents `BB_ERR_STALE`):**
   `bb_ingest()` ([blackbox_core.c](../components/blackbox_core/blackbox_core.c#L224-L231)) enforces global monotonicity (`sample->timestamp_us >= core->latest_ts` and `>= core->last_tick_us`). Because `mpu_acq_task` (`I2C0`, `~1.6 ms`) and `bmi_acq_task` (`SPI3`, `~0.1 ms`) run concurrently as separate FreeRTOS tasks, **`core_fsm_task` (Prio 10)** stamps `sample.timestamp_us = esp_timer_get_time()` immediately upon dequeuing from `q_samples` (preemption latency `< 15 µs`) and calls `bb_tick()` **after** draining `q_samples`.
2. **Non-Blocking Producer Push:**
   Both IMU tasks push with `xQueueSend(q_samples, &sample, 0)` (zero block time) and increment a drop counter if full, preserving exact `10 ms` `xTaskDelayUntil()` cadence.
3. **Trigger Source Fallback (Boot & Runtime):**
   If `MPU6050` fails at boot or times out for `>= 500 ms` mid-run while `BMI160` is live, `core_fsm_task` switches `trigger_sensor` from `BB_SENSOR_0` to `BB_SENSOR_1` when idle, stamps `BB_EVENT_FLAG_TRIG_SPI`, and halves the window to `500 + 500` records (`~5s + 5s` at `100 rec/s`, staying under `BB_MAX_POST_US = 6.5 s`).
4. **Reboot `event_id` Continuity & Reader-Lease Concurrency:**
   `app_main()` calls `bb_storage_find_max_event_id()` (streaming directory scan, `0 B` array RAM, no file-count cap) to set `next_event_id = max_id + 1` and initialize stored `event_count`. `next_event_id` advances only after `BB_COMPLETE_OK`. Pinned Core 0 `httpd` streams `1 KiB` chunks via static buffers and reader-lease outside the Storage mutex (`CONFIG_FATFS_FS_LOCK=16`, `CONFIG_FATFS_LFN_NONE=y`).

---

## 3. FreeRTOS Time-Scheduling Boundaries, Memory & Verified Bus Map

### 3.1 Dual-Core FreeRTOS Schedule (`CONFIG_FREERTOS_HZ = 1000`, `MAIN_TASK_STACK = 6144 B`)

| Task | Owner | Core | Prio | Period / Trigger | Phase | WCET Budget | Stack (Target `>= 25%` HWM) | IPC / Sync Primitives |
|---|---|---|---|---|---|---|---|---|
| `core_fsm_task` | **Trialdy** | **1** | **10** | Event-driven (`q_samples`, `10 ms` max wait) | — | `<= 0.5 ms` | `4096 B` | `xQueueReceive(q_samples)`, non-blocking `q_write_req`/`q_write_done`, `portMUX_TYPE` status push (`2 Hz`) |
| `bmi_acq_task` | **Abraham** | **1** | **9** | Periodic `100 Hz` (`10 ms` `xTaskDelayUntil`) | `+5 ms` | `<= 0.3 ms` | `3072 B` | `SPI3` DMA polling → `xQueueSend(q_samples, 0)` |
| `mpu_acq_task` | **Dzikra** | **1** | **8** | Periodic `100 Hz` (`10 ms` `xTaskDelayUntil`) | `0 ms` | `<= 2.0 ms` (`10 ms` cap) | `3072 B` | `I2C0` ISR-blocked read → `xQueueSend(q_samples, 0)` |
| `storage_writer_task` | **Aditya** | **0** | **6** | Event-driven (`q_write_req`, `portMAX_DELAY`) | — | `<= 300 ms` / event | `8192 B` | `q_write_req` / `q_write_done` (depth 1), static `SemaphoreHandle_t` mutex, atomic status |
| `httpd` (ESP-IDF) | **Fakih** | **0** | **5** | Socket events (`GET /`, `/download`) | — | `1 KiB` chunks | `8192 B` | `portMUX_TYPE` status read, Storage reader-lease (`CONFIG_FATFS_FS_LOCK=16`) |
| `ui_oled_task` | **Fakih** | **0** | **2** | Periodic `2 Hz` (`500 ms` `xTaskDelayUntil`) | — | `<= 30 ms` | `4096 B` | `portMUX_TYPE` status read, lock-free `bb_storage_get_status()`, `I2C_NUM_1` OLED flush |
| IDF System (`wifi`, `esp_timer`, `sys_evt`, `tiT`) | Espressif | **0** / Any | `23 / 22 / 20 / 18` | Internal IDF | — | IDF defaults | IDF defaults | Keep all app tasks strictly `< 18` |

### 3.2 Core 1 Schedulability (Rate-Monotonic Check)

$$U_{\text{Core 1}} = \frac{0.3\text{ ms}}{10\text{ ms}} (\text{BMI}) + \frac{2.0\text{ ms}}{10\text{ ms}} (\text{MPU I2C}) + \frac{2 \times 0.5\text{ ms}}{10\text{ ms}} (\text{FSM}) = 33\% \ll 69.3\% \text{ (Liu–Layland bound, } n=3\text{)}$$

Because `I2C_NUM_0` blocks on its hardware interrupt semaphore rather than busy-waiting, actual active CPU load on Core 1 is **`< 6%`**, and even a hard `10 ms` I2C fault timeout on `mpu_acq_task` (Prio 8) is preempted cleanly by both `bmi_acq_task` (Prio 9) and `core_fsm_task` (Prio 10).

### 3.3 Memory & Stack Footprint (`ESP32-S3-WROOM-1-N16R8`)

| Resource | Budget / Measured | Headroom |
|---|---|---|
| Application Binary (`esp32s3_motion_blackbox.bin`) | `920 KiB` (`0xe5ec0 B`) | `factory` partition `2 MB` (`16 MB` physical Flash) → **`55%` free** |
| Internal `DIRAM` Static Usage | `117.7 KiB` (`34.45%`) | **`218.8 KiB` (`224,033 B`) free** for runtime task stacks (`30 KiB`) and Wi-Fi/lwIP |
| `q_samples` Static Queue (`32 × 40 B`) | `1,280 B` (`1.25 KiB`) | Holds `160 ms` of dual-sensor burst traffic without drops |
| Static Capture + Writer Buffers (`5s + 5s` in Octal PSRAM) | `2001` samples (`~200 KiB` `EXT_RAM_BSS_ATTR`) | Fits inside `8 MB` Octal PSRAM (`> 97%` PSRAM free) |

### 3.4 Hardware-Verified Bus & GPIO Pin Map (`test_hw` PASS — `0` Errors)

| Bus / Peripheral | Owner | ESP-IDF Driver / Speed | Verified GPIOs (`board_config.h`) | HW Status |
|---|---|---|---|---|
| `SPI2_HOST` (`v474` microSD, `VCC -> 5V`) | **Aditya** | `sdspi` + `FATFS`, Mode 0, `4 MHz` | `CS=10, MOSI=11, SCLK=12, MISO=13` | **HW PASS** (`SC16G`, `101–102 ms` self-test) |
| `SPI3_HOST` (`BMI160` 4-wire SPI, `3.3V`) | **Abraham** | `spi_master`, Mode 0, `2 MHz` | `CS=4, MOSI=5, SCLK=6, MISO=7` | **HW PASS** (`CHIP_ID=0xD1`, `~1008 mg`) |
| `I2C_NUM_0` (`GY-521 MPU6050`, `3.3V`) | **Dzikra** | `driver/i2c_master.h`, `100 kHz`, `0x68` | `SDA=17, SCL=18` | **HW PASS** (`WHO_AM_I=0x75`, `~1025 mg`) |
| `I2C_NUM_1` (`SSD1306` 128×32 OLED, `3.3V`) | **Fakih** | `driver/i2c_master.h`, `100 kHz`, `0x3C` | `SDA=1, SCL=2` | **HW PASS** (`0x3C` live render) |

*Avoided ESP32-S3 pins:* `0, 3, 45, 46` (strapping), `19, 20` (USB-Serial/JTAG), `22..25` (unavailable), `26..32` (internal Flash), `33..37` (Octal PSRAM), `43, 44` (UART0).
