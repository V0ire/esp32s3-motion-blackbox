# Internal Team Coordination & 7-Day Execution Plan

> **Internal Only:** This document tracks team ownership, integration waves, hardware checks, and course delivery tasks. Keep public-facing technical documentation in `README.md` and `docs/ARCHITECTURE.md`. Delete or `.gitignore` this file if publishing the repository publicly later.

---

## 1. Team & Component Ownership

| Member | Owned Component | Core Responsibility | Status |
|---|---|---|---|
| **Trialdy** | `components/blackbox_core/` + `main/` | Event FSM, record-safe `LwRB v3.3.0` (`lwrb_overwrite_records`), FreeRTOS dual-core orchestration, pin lock & runtime profiling | Core `3/3` + ASan/UBSan PASS; unified FW linked (`0` warn); HW `TBD` |
| **Aditya** | `components/blackbox_storage/` | SDSPI/FATFS mount (`format_if_mount_failed=false`), `.TMP -> fsync -> .CSV`, IEEE `CRC-32`, static `mutex`, Phase 11 reader-lease | Storage `9/9` host PASS; FW linked; HW `TBD` |
| **Dzikra** | `components/blackbox_imu_i2c/` | `MPU6050` 14-byte burst driver (`i2c_master`), 35 ms wake-up, strict `WHO_AM_I == 0x68`, `<= 10 ms` timeout | FW linked; HW `TBD` (must verify `0x68` vs `MPU9250` `0x71`) |
| **Abraham** | `components/blackbox_imu_spi/` | `BMI160` SPI3 Mode 0 driver, `DMA_ATTR` static buffers, `0x7F` SPI-mode switch, `CHIP_ID == 0xD1`, `±16g` (`2048 LSB/g`) | FW linked; HW `TBD` |
| **Fakih** | `components/blackbox_interface/` | Wi-Fi `SoftAP` (`192.168.4.1`), chunked 1 KiB reader-lease HTTP portal, `portMUX_TYPE` status, LED / gated `SSD1306` OLED | FW linked; HW `TBD` (confirm physical OLED vs LED) |

---

## 2. Shared Team Milestones (7-Day Integration Waves)

| Milestone | Target | Owners | Exit Criteria |
|---|---|---|---|
| **M1 — Hardware & Pin Lock** | **Day 1 (Today)** | All 5 | Photo inventory of all physical parts (ESP32-S3 board model & Flash `>= 4 MB`, microSD 3.3V + FAT32 card, MPU6050/9250, BMI160 4-wire SPI breakout, OLED/LED). Buy missing parts locally today. Lock verified GPIOs in `main/board_config.h`. Confirm lecturer rubric on 3rd-party modifications & OLED vs LED. |
| **M2 — Storage + SoftAP Spine (Wave 1)** | **Day 2** | Trialdy + Aditya + Fakih | Bare ESP32-S3 boots & broadcasts `BlackBox_ESP32S3` (`192.168.4.1`). Physical microSD passes `bb_storage_self_test()` on `SPI2_HOST`. At least 1 `.CSV` written and downloaded cleanly on a phone. |
| **M3 — Dual-IMU Live Capture (Wave 2)** | **Day 3–4** | All 5 | Physical `MPU6050` (`I2C_NUM_0`) + `BMI160` (`SPI3_HOST`) stream at 100 Hz. Tap breadboard -> `E0000001.CSV` saved -> reboot -> tap -> `E0000002.CSV` -> open & plot waveform on laptop. |
| **M4 — Fault, Concurrency & Resource Proof** | **Day 5–6** | All 5 | Pass 3 fault tests (boot without SD, unplug 1 sensor mid-run, phone download **during** live shake). Log `uxTaskGetStackHighWaterMark()` (`>= 25%` free), `esp_get_minimum_free_heap_size()`, actual Hz, and SD write ms. |
| **M5 — Code Freeze & Demo Rehearsal** | **Day 7** | All 5 | Zero code edits on Day 7. Rehearse 3-minute tap -> save -> phone download demo; every member ready for technical Q&A on their component & FreeRTOS. |

---

## 3. Detailed Individual Checklists

### Trialdy (`blackbox_core` + `main/`)
- [ ] **Today:** Invite Aditya, Dzikra, Abraham, Fakih to the private GitHub repo; lock final GPIO pins in `main/board_config.h` once exact ESP32-S3 board is confirmed; check lecturer 3rd-party modification rule.
- [ ] **Day 1–2:** Flash bare ESP32-S3 (`idf.py flash monitor`), confirm SoftAP & tasks start cleanly, verify reboot `event_id` continuity (`discover_next_event_id()`).
- [ ] **Day 3–4:** Integrate MPU6050 + BMI160 pins, verify both `sensor=1` and `sensor=2` rows in saved `.CSV`, tune `BB_TRIG_HIGH_MG`/`LOW_MG` and pre/post counts.
- [ ] **Day 5–6:** Log task stack HWM (`>= 25%` free), min free heap, and capture loop timing under load.
- [ ] **Day 7:** Freeze `main` and lead demo rehearsal.

### Aditya (`blackbox_storage`)
- [ ] **Today:** Clone repo, confirm `idf.py build` + `blackbox_storage` `9/9` host tests pass locally, verify 3.3V-safe microSD module & FAT32 card (`8–32 GB`).
- [ ] **Day 2:** Wire microSD on `SPI2_HOST`, pass `bb_storage_init()` + `bb_storage_self_test()` (drop `BB_SD_MAX_FREQ_KHZ` to `4000` if long jumpers cause CRC errors).
- [ ] **Day 3–4:** Inspect saved `E*.CSV` on PC (verify headers, `offset_ms`, `# END_EVENT` `CRC-32`) and measure real SD write duration (`ms`).
- [ ] **Day 5–6:** Verify missing-SD boot enters `DEGRADED` without auto-formatting; run concurrent download + write stress test with Fakih.

### Dzikra (`blackbox_imu_i2c`)
- [ ] **Today:** Clone repo & verify ESP-IDF `v5.4` builds locally; inspect physical IMU chip marking (`MPU6050` `0x68` vs `MPU9250` `0x71`) and confirm 3.3V wiring (`AD0 -> GND`).
- [ ] **Day 2–3:** Wire `MPU6050` to `I2C_NUM_0`, pass `bb_mpu6050_self_test()`, verify stationary gravity reads `~1000 mg` and taps spike `> 2000 mg`.
- [ ] **Day 4–5:** Verify unplugging SDA/SCL mid-run fails cleanly within `<= 10 ms` without hanging Core 1; verify axis orientation vs BMI160.

### Abraham (`blackbox_imu_spi`)
- [ ] **Today:** Clone repo & verify ESP-IDF `v5.4` builds locally; inspect physical `BMI160` 4-wire SPI pins (`SDA/SDI=MOSI`, `SDO/SA0=MISO`, `SCL/SCK=SCLK`, `CSB=CS`, strict `3.3V` without I2C MOSFET shifters).
- [ ] **Day 2–3:** Wire `BMI160` to dedicated `SPI3_HOST`, pass `bb_bmi160_self_test()` (`CHIP_ID = 0xD1`, Mode 0, `2 MHz`, `PMU_STATUS` Accel Normal), verify stationary `~1000 mg` and shock spikes.
- [ ] **Day 4–5:** Confirm zero SPI3/DMA faults during active SD writes on `SPI2_HOST`; test unplugging CS/MISO gracefully; assist with dual-sensor CSV waveform plot.

### Fakih (`blackbox_interface` + LED/OLED)
- [ ] **Today:** Clone repo & verify ESP-IDF `v5.4` builds locally; confirm physical `SSD1306` OLED (`0x3C`, 3.3V) vs LED + `220–330 Ω` resistor.
- [ ] **Day 2:** Connect phone/laptop to `BlackBox_ESP32S3` (`192.168.4.1`), verify live HTML status, completed file list, `.CSV` download byte match, and `400` rejection on `.TMP` or `../`.
- [ ] **Day 3–4:** Wire LED (solid = `RECORDING`, blink = `IDLE`/`FAULT`); if OLED is physically available, wire on `I2C_NUM_1` (`BB_ENABLE_OLED = 1`) and add minimal `1–2 Hz` status screen.
- [ ] **Day 5–6:** Test phone download **while** shaking board, plus mid-download Wi-Fi disconnect verifying `bb_storage_get_active_reader_count()` returns to `0`.
