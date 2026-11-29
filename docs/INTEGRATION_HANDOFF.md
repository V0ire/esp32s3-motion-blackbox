# 3-Minute Engineering Handoff — Motion Event Black Box

**Target:** ESP32-S3 · ESP-IDF `v5.4.4` (C, FreeRTOS) | **Locked Scope:** Motion Event Black Box (`ADXL345` SPI, `MPU6050` I2C, `microSD` SPI, `SSD1306 OLED` I2C, SoftAP/HTTP, `blackbox_core`, `blackbox_storage` CSV v1) | **Deadline:** ~7 Days  
*(Archived DC Power Glitch docs — MCP3008, INA219, CSV v2 — are excluded from this milestone.)*

---

## 1. Component Readiness Matrix (Evidence-Based)

| Component (Owner) | Canonical Source | `SOURCE READY` | `HOST TEST PASS` | `FW LINKED` | `UNVERIFIED ON HW` | Actual Gaps / Notes |
|---|---|---|---|---|---|---|
| `blackbox_storage` (**Aditya**) | Repo `components/blackbox_storage/` (2,051 LOC, CSV v1 + Phase 11 reader-lease) | **YES** | **YES** (`9/9` PASS) | **YES** (`205,056 B`, `0` warn, IDF `v5.4.4`) | **YES** | Ignore stale copy in `components.zip` (1,197 LOC). Pins default to `GPIO_NUM_NC`. |
| `blackbox_core` (**Trialdy**) | Local `components/blackbox_core/` (356 LOC + patched `LwRB v3.3.0`) | **YES** *(pure C11 FSM only)* | **YES** (`3/3` normal + `3/3` ASan/UBSan) | **NO** *(host-only so far)* | **YES** | Missing FreeRTOS `main.c` glue. `bb_sensor_id_t` name collides with `blackbox_storage.h`. |
| `blackbox_imu_i2c` (**Dzikra**) | Hardened in local `imu_integration_workbench/` (raw copy in `components.zip`) | **YES** *(workbench; not imported)* | **YES** (`9/9` mocked dual-IMU) | **YES** *(workbench ELF, IDF `v5.4.4`)* | **YES** | Discard duplicate `blackbox_imu.zip` (legacy `driver` dep). Must verify physical chip `0x68` vs MPU9250 `0x71`. |
| `blackbox_imu_spi` (**Abraham**) | Hardened in local `imu_integration_workbench/` (raw copy in `components.zip`) | **YES** *(workbench; not imported)* | **YES** (`9/9` mocked dual-IMU) | **YES** *(workbench ELF, IDF `v5.4.4`)* | **YES** | Must use workbench copy (`DMA_ATTR` static buffers); raw zip passes stack arrays to DMA SPI. |
| `blackbox_interface` + `bb_oled_ssd1306` (**Fakih**) | Hardened in local `interface_integration_workbench/` (raw zip is PlatformIO / IDF `6.1.0`) | **YES** *(workbench; not imported)* | **YES** (`16/16` mocked host tests) | **YES** (`920,076 B` combined build, IDF `v5.4.4`) | **YES** | Drop PlatformIO/IDF `6.1.0` wrapper. Ensure `/download` uses Phase 11 reader-lease. OLED HW availability `TBD`. |
| Unified `main/main.c` + `partitions.csv` (**Trialdy + Aditya**) | **None** (3 separate smoke-test `main.c` files exist) | **NO** | N/A | **NO** | **YES** | Must create 1 FreeRTOS orchestrator + `partitions.csv` (`>= 1.5 MB`). |

---

## 2. System Architecture, State Machine & Runtime Flow

### 2.1 Dual-Core Task & Bus Ownership (`flowchart LR` — 10 Nodes)

*Shapes: `([HW])` hardware · `[Task/Module]` firmware · `[(Buffer/SD)]` memory/storage. Arrows: `==>` 100 Hz path · `-->` sync/bus · `-.->` queue/lock-free.*

```mermaid
flowchart LR
    MPU(["MPU6050 IMU\nI2C_NUM_0 (0x68)"])
    ADXL(["ADXL345 Accel\nSPI3_HOST Mode 3"])

    subgraph C1["ESP32-S3 Core 1: Hard Real-Time"]
        CAP["capture_core_task\nPrio 10 • 100 Hz\nIMUs + blackbox_core"]
        MEM[("Static SRAM\nLwRB + event_buf\nCore 1 Owned")]
    end

    subgraph C0["ESP32-S3 Core 0: Storage, Network & UI"]
        WRT["storage_writer_task\nPrio 6 • >=6 KiB\nblackbox_storage"]
        HTTP["Wi-Fi + httpd\nPrio 5 • >=6 KiB\nSoftAP 192.168.4.1"]
        UI["ui_task\nPrio 2 • 4 KiB\nblackbox_interface"]
    end

    SD[("microSD FAT32\nSPI2_HOST Mode 0")]
    OLED(["LED / SSD1306 OLED\nI2C1 pref. / I2C0 (0x3C)"])
    USER(["Phone / PC Browser\nSoftAP Client"])

    MPU ==>|"I2C_NUM_0"| CAP
    ADXL ==>|"SPI3_HOST"| CAP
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

### 2.2 System Lifecycle & Fault Recovery (`stateDiagram-v2`)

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

### 2.3 Trigger, Atomic Persistence & Safe SoftAP Download (`sequenceDiagram`)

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

## 3. Data & Interface Contract

| Boundary / Header | Actual Structs & Units | Error Contract | Ownership, Lifetime & Concurrency Rules |
|---|---|---|---|
| **IMU I2C** (`blackbox_imu_i2c.h`) | `bb_mpu6050_sample_t`: `int64_t timestamp_us`, `int32_t accel_{x,y,z}_mg`, `int32_t gyro_{x,y,z}_mdps`, `int16_t temp_c_x100` | `esp_err_t` (`ESP_OK`, `ESP_ERR_INVALID_ARG/STATE`, I2C timeout) | Called only from Core 1. Guard `timestamp_us >= 0` before uint64 cast. Use I2C `mutex` (`< 4 ms` OLED hold) if sharing `I2C_NUM_0` with OLED. |
| **IMU SPI** (`blackbox_imu_spi.h`) | `bb_adxl345_sample_t`: `int64_t timestamp_us`, `int32_t accel_{x,y,z}_mg` (Full-Res `±16g`, `256 LSB/g`) | `esp_err_t` (`ESP_OK`, `ESP_ERR_NOT_FOUND` if `DEVID != 0xE5`) | Called only from Core 1. Dedicated `SPI3_HOST` with `DMA_ATTR` static buffers (from workbench). |
| **Core** (`blackbox_core.h`) | `bb_sample_t`: `bb_sensor_id_t` (`0/1`), `uint8_t valid`, `uint64_t timestamp_us`, `int32_t accel_mg[3]` (32 B, **accel-only**). `bb_job_t`: `const bb_sample_t *samples`, `count`, `pre_count`, `trigger_index`, `trigger_timestamp_us`, `token`, `early_history`, `timed_out` | `bb_err_t` (`BB_OK`, `BB_ERR_ARG/STATE/STALE/TOKEN`); completion: `BB_COMPLETE_OK/FAIL` | **Single-owner on Core 1** (zero `mutex`). Caller owns static `bb_core_t`, `history_mem`, `event_buf`. `event_buf` stays immutable from `bb_take_event()` until Core 1 calls `bb_complete(token, result)`. |
| **Storage** (`blackbox_storage.h`, CSV v1) | `bb_storage_sample_t`: `uint64_t timestamp_us`, `int32_t offset_ms`, `uint8_t sensor_id` (`1=MPU6050`, `2=ADXL345`), `accel_{x,y,z}_mg`, `gyro_{x,y,z}_mdps`. `bb_event_record_t`: `format_version=1`, `event_id` (`1..0x0FFFFFFF`), `sample_count` (`1..2048`), IEEE 802.3 CRC-32 | `esp_err_t` (`ESP_OK`, `ESP_ERR_INVALID_ARG/STATE/SIZE`, `ESP_ERR_NO_MEM` on `ENOSPC`, `ESP_ERR_INVALID_CRC`, `ESP_FAIL`) | Synchronous blocking write (Core 0 only). Static `mutex` serializes writes/list/verify/deinit. `bb_storage_get_status()` is lock-free (`__atomic_load_n`). `format_if_mount_failed` MUST stay `false`. |
| **Interface** (`blackbox_interface.h`) | `bb_interface_status_t`: `bb_sys_state_t` (`BOOT/IDLE/RECORDING/FAULT`), `imu_i2c_ok`, `imu_spi_ok`, `sd_ok`, `event_count`, `ap_active`, `connected_clients` | `esp_err_t` (`bb_interface_init`, `bb_interface_start`) | Status guarded by `portMUX_TYPE` spinlock (copy struct only; zero I/O inside critical section). |

**4 Mandatory Integration Rules & Fixes:**
1. **Fix `bb_sensor_id_t` collision before first compile:** `blackbox_core.h` (`BB_SENSOR_0=0, BB_SENSOR_1=1`) and `blackbox_storage.h` (`BB_SENSOR_MPU6050_I2C=1, BB_SENSOR_ADXL345_SPI=2`) both define `bb_sensor_id_t`. Rename one typedef and map IDs explicitly.
2. **Prevent post-reboot `event_id` collision:** `blackbox_core` resets `next_token = 1` on reboot, while `blackbox_storage` rejects overwriting `E0000001.CSV`. Scan SD at boot via `bb_storage_list_completed_events()` to set `next_event_id = max_id + 1`.
3. **MVP gyro policy:** `bb_sample_t` holds accel only. For 7-day MVP, zero-fill `gyro_*_mdps` in the writer adapter (or extend `bb_sample_t` to 48 B and re-run host tests).
4. **`vfs_fat.c` HTTP concurrency (`ESP-IDF v5.4.4`):** Never call raw `opendir()`/`stat()` from HTTP handlers during writes. Use `bb_storage_list_completed_events()`, validate names with `bb_storage_is_completed_event_filename()`, and stream via Phase 11 reader-lease (`open_completed_event` / `read_event_chunk` / `close_event_reader` — runs `fopen`/`fread` outside Storage `mutex`, preserving `<= max_open_files - 1` streams with `CONFIG_FATFS_FS_LOCK=16`).

---

## 4. RTOS, Flash & Pinout Budgets

### 4.1 FreeRTOS Task Schedule (`CONFIG_FREERTOS_HZ = 1000`, `MAIN_TASK_STACK = 6144 B`)

| Task | Core | Prio | Period / Trigger | Stack Budget (Target `>= 25%` HWM) | IPC / Sync Used |
|---|---|---|---|---|---|
| `capture_core_task` | **Core 1** | **10** | `100 Hz` (`10 ms` via `xTaskDelayUntil()`) | `4096 B` | Exclusive `blackbox_core`; non-blocking `q_write_req`/`q_write_done`; `portMUX_TYPE` status push (2 Hz) |
| `storage_writer_task` | **Core 0** | **6** | Event-driven (`xQueueReceive`, `portMAX_DELAY`) | `>= 6144 B` (`8192 B` rec.) | `q_write_req` / `q_write_done` (depth 1); `blackbox_storage` static `mutex` |
| `httpd` (ESP-IDF) | **Core 0** | **5** | HTTP requests (`GET /`, `/download`) | `>= 6144 B` *(raise from 4096 default)* | `portMUX_TYPE` status read; Phase 11 reader-lease (1 KiB chunk buf) |
| `ui_task` | **Core 0** | **2** | `1–5 Hz` (`vTaskDelay`) | `4096 B` | `portMUX_TYPE` status read; lock-free `bb_storage_get_status()`; I2C `mutex` only if OLED shares `I2C_NUM_0` |
| IDF System (`wifi`, `esp_timer`, `sys_evt`, `tiT`) | Core 0 / Any | `23 / 22 / 20 / 18` | Internal IDF | IDF defaults | Internal IDF (never place app tasks above prio 18) |

### 4.2 Flash Partition & Static SRAM Budget

| Resource | Measured / Target | Requirement / Limit |
|---|---|---|
| Combined Firmware Size | `920,076 B` (~898 KiB workbench, pre-Core) | **Default 1 MiB factory partition will overflow.** Add custom `partitions.csv` with `factory` app **`>= 1.5–2.0 MB`**. |
| Physical Flash & PSRAM | **`TBD`** (unconfirmed ESP32-S3 board variant) | Requires **`>= 4 MB` Flash**. Do not assume PSRAM is available. |
| Static Sample Buffers | Start **`2s + 2s`** (`400 + 1 + 400 = 801` samples): `history_mem` (~13 KiB) + `event_buf` (~26 KiB) + writer conversion (~38 KiB) `≈ 77 KiB` | Scale toward `5s + 5s` (`2001` samples, `<= 2048` cap) **only** after verifying `esp_get_minimum_free_heap_size()` on target HW. |

### 4.3 Bus & GPIO Ownership (All Physical Pins `TBD / UNVERIFIED ON HW`)

| Bus / Peripheral | Owner | Mode / Clock | Physical GPIO Assignment |
|---|---|---|---|
| `SPI2_HOST` (`microSD`) | `blackbox_storage` (`manage_spi_bus=true`) | SPI Mode 0, `4–10 MHz` breadboard (`<= 20 MHz`), `max_transfer_sz=4000` | `MOSI/MISO/SCLK/CS`: **`TBD`** *(header default `GPIO_NUM_NC`)* |
| `SPI3_HOST` (`ADXL345`) | `blackbox_imu_spi` (`manage_spi_bus=true`) | SPI Mode 3, `2 MHz`, separate from `SPI2_HOST` | `MOSI/MISO/SCLK/CS`: **`TBD`** *(example `11/13/12/10` unverified)* |
| `I2C_NUM_0` (`MPU6050`) | `blackbox_imu_i2c` (or central bus owner) | `400 kHz` (`driver/i2c_master.h`), addr `0x68` | `SDA/SCL`: **`TBD`** *(example `8/9` unverified)* |
| `I2C_NUM_1` *(preferred)* or shared `I2C_NUM_0` (`OLED`) | `blackbox_interface` / `bb_oled_ssd1306` | `400 kHz` (`driver/i2c_master.h`), addr `0x3C` | `SDA/SCL`: **`TBD`** *(see I2C isolation note below)* |
| Status LED (`blackbox_interface`) | `blackbox_interface` | GPIO Output (strict **3.3V** logic everywhere) | `LED`: **`TBD`** *(placeholder `GPIO_NUM_2` unverified)* |

> **I2C Bus Isolation Note:** Prefer placing the `SSD1306 OLED` on **`I2C_NUM_1`** (ESP32-S3 has 2 hardware I2C controllers) to eliminate bus contention with 100 Hz `MPU6050` on `I2C_NUM_0`. If GPIO constraints force sharing `I2C_NUM_0`, share one `i2c_master_bus_handle_t` via `existing_bus` and **bound each OLED `mutex` hold to `< 4 ms`** (page-chunked updates, never a single ~23 ms full-frame transfer) so Core 1 never misses its 10 ms sampling period.

*Forbidden ESP32-S3 pins:* `0, 3, 45, 46` (strapping), `19, 20` (USB-JTAG), `22..25` (invalid), `26..32` (SPI Flash), `33..37` (Octal PSRAM if N16R8 — `TBD`).

---

## 5. 7-Day Action List (5 Members)

| Member | Immediate Task (First 24h) | Days 2–6 Execution | Key Blocker to Clear | Definition of Done (DoD) |
|---|---|---|---|---|
| **Trialdy** *(Core + Orchestrator)* | Push `components/blackbox_core/` to shared repo; rename `bb_sensor_id_t` collision; lock `board_config.h` pins with team. | Write unified `main/main.c` (`capture_core_task` Core 1 + `storage_writer_task` Core 0 + `q_write_req`/`q_write_done` + boot `event_id` scan); integrate & profile HWM/heap. | Waiting on Aditya's hardened workbenches & confirmed physical GPIO pinout. | Tap triggers event -> `E*.CSV` saved -> `bb_complete(OK)` -> reboot creates next ID; Core 1 holds 100 Hz with `>= 25%` stack HWM. |
| **Aditya** *(Storage)* | Import hardened workbenches into canonical ESP-IDF `v5.4.4` repo; add `partitions.csv` (`>= 1.5–2.0 MB`). | Bring up physical microSD on `SPI2_HOST`; run `bb_storage_self_test()`; support fault tests (SD removed / full card). | Physical 3.3V microSD module + FAT32 card availability & breadboard SPI stability. | Real `.CSV` written on microSD passes `bb_storage_verify_event_file()` (CRC-32) and opens cleanly on PC. |
| **Dzikra** *(MPU6050 I2C)* | Photo & inspect physical I2C IMU module; confirm **MPU6050 (`WHO_AM_I=0x68`) vs MPU9250 (`0x71`)**. | Run `bb_mpu6050_self_test()` on `I2C_NUM_0`; verify `~1000 mg` gravity at rest & `<= 10 ms` I2C timeout; test coexistence if OLED shares `I2C_NUM_0`. | Physical chip might be MPU9250 (needs ID/register adjustment) or missing hardware. | 100 Hz MPU6050 samples feed `blackbox_core` cleanly without NACK stalls. |
| **Abraham** *(ADXL345 SPI)* | Confirm physical ADXL345 module availability & 3.3V wiring (CS/SDO/SDA/SCL pins in 4-wire SPI mode). | Run workbench `bb_adxl345_self_test()` (`DEVID=0xE5`) on `SPI3_HOST`; verify shock spike amplitude (`mg`) & zero SPI contention during SD writes. | Physical ADXL345 availability; breadboard SPI Mode 3 signal integrity. | 100 Hz ADXL345 samples feed `blackbox_core` with zero DMA faults during active SD writes. |
| **Fakih** *(Interface + OLED)* | Confirm **physical SSD1306 OLED (`0x3C`)** availability (vs LED fallback); port workbench `/download` to Phase 11 reader-lease if not yet switched. | Raise `httpd` stack to `>= 6144 B`; test SoftAP `192.168.4.1` on phone (status, file list, `.CSV` download) + LED/OLED updates (`I2C_NUM_1` pref.). | Physical OLED missing/wrong controller (`SH1106` vs `SSD1306`); mid-download reader leak. | Phone downloads verified `E*.CSV` during active 100 Hz capture with `active_readers` returning to `0` on disconnect. |

**Compressed 7-Day Gate:** **D1** Lock Motion + HW inventory + import workbenches + `partitions.csv` → **D2** Clean unified build + per-peripheral `self_test()` → **D3–D4** Full tap-to-SD-to-phone vertical slice → **D5–D6** Concurrency/fault tests + HWM/heap/timing logs → **D7** Code freeze + 3-min demo rehearsal.
