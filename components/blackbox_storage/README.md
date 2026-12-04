# blackbox_storage

ESP-IDF v5.4 component that writes motion event records from `blackbox_core` to a FAT32 microSD card over SDSPI (`SPI2_HOST`) and serves finalized files through reader leases.

## Responsibilities

- Initialize `SPI2_HOST`, configure internal SPI pull-ups, and mount FATFS via `esp_vfs_fat_sdspi_mount()`.
- Reject `format_if_mount_failed = true` to prevent accidental data loss.
- Write versioned CSV (`v1`) event files with an IEEE 802.3 `CRC-32` footer (`# END_EVENT`).
- Use two-phase finalization (`.TMP` -> `fflush` -> `fsync` -> `fclose` -> rename `.CSV`) so HTTP clients never see partial files.
- Provide mutex-free chunked reads (`bb_storage_open_completed_event`, `read_event_chunk`, `close_event_reader`) so downloads run concurrently with SD writes.
- Own no FreeRTOS tasks and read no IMU sensors directly.

## Component Files and Dependencies

- `CMakeLists.txt`, `include/blackbox_storage.h`, `blackbox_storage.c`, `tests/test_blackbox_storage_host.c`
- `REQUIRES`: `esp_driver_sdspi`, `esp_driver_spi`, `esp_driver_gpio`
- `PRIV_REQUIRES`: `fatfs`, `sdmmc`, `vfs`, `log`, `freertos`

## Public API Summary

| Function | Action | Primary Return Codes |
|---|---|---|
| `bb_storage_init(cfg)` | Validate pins and config, set SPI pull-ups, initialize SPI bus, and mount FATFS | `ESP_OK`, `ESP_ERR_INVALID_ARG`, `ESP_ERR_INVALID_STATE`, `ESP_FAIL` |
| `bb_storage_deinit()` | Unmount FATFS and free owned SPI bus (blocked while readers are active) | `ESP_OK`, `ESP_ERR_INVALID_STATE`, `ESP_FAIL` |
| `bb_storage_get_status()` | Read operational state atomically without waiting for SD I/O | `bb_storage_status_t` |
| `bb_storage_status_to_str(st)` | Return status name string | `const char *` |
| `bb_storage_get_stats(out)` | Copy write counters and FAT partition capacity | `ESP_OK`, `ESP_ERR_INVALID_ARG` |
| `bb_storage_validate_event(ev)` | Check format version, event ID, sample bounds (`1..2048`), and pointers | `ESP_OK`, `ESP_ERR_INVALID_ARG`, `ESP_ERR_INVALID_SIZE` |
| `bb_storage_compute_samples_crc32(...)` | Compute IEEE 802.3 CRC-32 over the sample array | `uint32_t` |
| `bb_storage_build_event_paths(...)` | Build `<mount>/E<7-HEX>.TMP` and `.CSV` 8.3 paths | `ESP_OK`, `ESP_ERR_INVALID_ARG`, `ESP_ERR_INVALID_SIZE` |
| `bb_storage_is_completed_event_filename(name)` | Return `true` only for `E<7 uppercase hex>.CSV` (`id != 0`) | `bool` |
| `bb_storage_format_event_csv(...)` | Serialize one event record to CSV v1 text in memory | `ESP_OK`, `ESP_ERR_INVALID_ARG`, `ESP_ERR_INVALID_SIZE` |
| `bb_storage_write_event(ev, ...)` | Write `.TMP`, flush and fsync, then rename to `.CSV` (no overwrite) | `ESP_OK`, `ESP_ERR_NO_MEM`, `ESP_ERR_INVALID_STATE`, `ESP_FAIL` |
| `bb_storage_verify_event_file(...)` | Parse a `.CSV` file and check headers, row order, count, and CRC-32 | `ESP_OK`, `ESP_ERR_NOT_FOUND`, `ESP_ERR_INVALID_CRC`, `ESP_FAIL` |
| `bb_storage_list_completed_events(...)` | List up to `max_files` completed `E*.CSV` names in FAT order | `ESP_OK`, `ESP_ERR_INVALID_STATE`, `ESP_FAIL` |
| `bb_storage_find_max_event_id(...)` | Stream directory entries to find max event ID and file count (0 B array RAM) | `ESP_OK`, `ESP_ERR_INVALID_STATE`, `ESP_FAIL` |
| `bb_storage_self_test()` | Run non-destructive write/verify/remove check on `BBTEST00.TMP`/`.CSV` | `ESP_OK` or error |
| `bb_storage_open_completed_event(...)` | Open a completed `.CSV` under a reader lease (reserves 1 slot for writer) | `ESP_OK`, `ESP_ERR_NOT_FOUND`, `ESP_ERR_NO_MEM`, `ESP_FAIL` |
| `bb_storage_read_event_chunk(...)` | Read a chunk from an open reader without holding the storage mutex | `ESP_OK`, `ESP_ERR_INVALID_STATE`, `ESP_FAIL` |
| `bb_storage_close_event_reader(...)` | Close the file handle and release the reader lease | `ESP_OK`, `ESP_ERR_INVALID_STATE` |
| `bb_storage_get_active_reader_count()` | Return the number of active open readers | `uint32_t` |

## CSV v1 Format and 8.3 Filenames

All event files use strict 8.3 names (`CONFIG_FATFS_LFN_NONE=y`):

- Active write: `/sdcard/E<7 uppercase hex>.TMP`
- Finalized event: `/sdcard/E<7 uppercase hex>.CSV` (for example `/sdcard/E0000001.CSV`)

Example file (`sensor`: `1` = MPU6050 I2C0, `2` = BMI160 SPI3):

```csv
# BLACKBOX_EVENT_FORMAT,v1
# event_id,1
# trigger_timestamp_us,5020000
# sample_rate_hz,100
# flags,0x00000001
# pre_event_samples,2
# post_event_samples,1
# sample_count,4
sample_idx,timestamp_us,offset_ms,sensor,ax_mg,ay_mg,az_mg,gx_mdps,gy_mdps,gz_mdps
0,5000000,-20,1,10,-15,998,100,-30,10
1,5010000,-10,2,18,-22,1004,0,0,0
2,5020000,0,1,2940,-510,1250,1450,320,-90
3,5030000,10,2,410,-95,1015,0,0,0
# END_EVENT,count=4,crc32=0x10BF5ABE
```

## Verification Status

- **Host Unit Tests:** `11/11` PASS (`gcc -std=c11 -Wall -Wextra -Werror -DBB_STORAGE_HOST_TEST -pthread`).
- **ESP32-S3 Firmware Build:** PASS on ESP-IDF v5.4 (`esp32s3`, zero warnings).
- **Hardware Verification:** PASS on `SC16G` (16 GB FAT32 SDHC) via `v474` microSD module (`VCC = 5V`, `SPI2_HOST` at `4 MHz`, `test_sd` and `test_hw` `0` errors).

```sh
gcc -std=c11 -Wall -Wextra -Werror -DBB_STORAGE_HOST_TEST -pthread \
  -Icomponents/blackbox_storage/include \
  components/blackbox_storage/blackbox_storage.c \
  components/blackbox_storage/tests/test_blackbox_storage_host.c \
  -o /tmp/test_bb_storage && /tmp/test_bb_storage && rm -rf build_test_sdcard
```

## Technical Limits

- **Power-loss safety:** `.TMP` + `fflush`/`fsync` + rename hides partial writes during normal operation. FAT32 is not a journaling filesystem; sudden power loss during sector writes can corrupt FAT structures.
- **Blocking I/O:** `bb_storage_write_event()` blocks on SPI transfers for tens to hundreds of milliseconds. Call it only from the Core 0 writer task, never from an ISR or 100 Hz IMU task.
- **Dedicated SPI bus and locking:** Mount the `v474` microSD on `SPI2_HOST` separate from `BMI160` (`SPI3_HOST`). Keep `CONFIG_FATFS_FS_LOCK=16` in `sdkconfig.defaults` and `mount_point <= 13` characters (`ESP_VFS_PATH_MAX - 2`). Close all HTTP readers before calling `bb_storage_deinit()`.

## Upstream References

Built on ESP-IDF v5.4 public APIs (`esp_vfs_fat.h`, `driver/sdspi_host.h`, Apache-2.0) and the Espressif SDSPI example (CC0-1.0).
