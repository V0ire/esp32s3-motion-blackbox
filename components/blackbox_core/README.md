# blackbox_core

Portable C11 motion-event capture core for the ESP32-S3 Motion Event Black Box. It allocates no heap memory, requires one owner task, and calls no drivers or RTOS APIs.

The core stores rolling sample history in a vendored `LwRB v3.3.0` ring modified for whole fixed-size records. See [UPSTREAM.md](UPSTREAM.md) for provenance and diff details.

## Memory and Ownership

The caller supplies and owns all memory:

- One zero-initialized `bb_core_t` context.
- One byte buffer for rolling history (`history_size` bytes).
- One `bb_sample_t` array for the event bank (`event_capacity` records).
- One owner task (`core_fsm_task` on Core 1). The core is not thread-safe.

All four spans (`core`, `cfg`, `history_mem`, `event_mem`) must stay live, writable, and non-overlapping. `bb_core_init` rejects overlaps, invalid sizes, and already-live contexts without modifying caller memory.

`sizeof(bb_sample_t)` is **40 bytes** (naturally aligned: sensor ID, validity flag, 64-bit timestamp, 3-axis accel, and 3-axis gyro). Compute exact buffer sizes with `sizeof(bb_sample_t)` on the target compiler:

- History size: `>= (pre_count + 1) * sizeof(bb_sample_t) + 1` bytes (includes 1 LwRB sentinel byte).
- Event bank capacity: `>= pre_count + 1 + post_count` records.

## Configuration and Units

| Field | Unit | Description |
|---|---|---|
| `bb_sample_t.timestamp_us` | microseconds | Monotonic owner clock |
| `bb_sample_t.accel_mg[3]` | milli-g | X, Y, Z linear acceleration |
| `bb_sample_t.gyro_mdps[3]` | milli-deg/s | X, Y, Z angular rate (`0` for accel-only IMUs) |
| `bb_config_t.high_mg` | milli-g | Magnitude threshold that starts trigger qualification |
| `bb_config_t.low_mg` | milli-g | Magnitude threshold that rearms the detector (`0 <= low < high`) |
| `bb_config_t.streak` | samples | Consecutive trigger-sensor samples at or above `high_mg` (`>= 1`) |
| `bb_config_t.pre_count` / `post_count` | records | Pre-trigger and post-trigger record counts (not seconds) |
| `bb_config_t.max_post_us` | microseconds | Post-capture timeout (required `> 0` when `post_count > 0`) |

Both `BB_SENSOR_0` and `BB_SENSOR_1` enter history. Only `trigger_sensor` updates the trigger streak and hysteresis state.

## State Machine Rules

- **Monotonic clock:** Timestamps must not decrease globally and must strictly increase per sensor. Older samples return `BB_ERR_STALE` and break an active trigger streak.
- **States:** `BB_STATE_MONITORING` -> `BB_STATE_POST_CAPTURE` -> `BB_STATE_EVENT_READY` -> `BB_STATE_EVENT_LEASED`.
- **Qualification:** `streak` consecutive trigger-sensor samples at or above `high_mg` disarm the detector and copy up to `pre_count` history records plus the trigger sample into `event_buf`.
- **Completion:** Post-capture ends when `post_count` records arrive or when `bb_tick()` reaches `trigger_timestamp_us + max_post_us` (`timed_out = 1`).
- **Rearm and suppression:** Only an accepted trigger-sensor sample at or below `low_mg` rearms the detector. Triggers while busy increment `suppressed_triggers`; the core never queues a second event.
- **Lease:** `bb_take_event()` hands out `const bb_sample_t *samples` and a unique `token`. The data stays immutable until `bb_complete()` reports that exact token with `BB_COMPLETE_OK` or `BB_COMPLETE_FAIL`.

## Minimal Usage

```c
#include "blackbox_core.h"

static bb_core_t core;
static uint8_t history[(8 + 1) * sizeof(bb_sample_t) + 1];
static bb_sample_t event_bank[8 + 1 + 16];

bb_config_t cfg = {
    .trigger_sensor = BB_SENSOR_0,
    .high_mg = 2000,
    .low_mg = 1200,
    .streak = 3,
    .pre_count = 8,
    .post_count = 16,
    .max_post_us = 2000000,
};

if (bb_core_init(&core, &cfg, history, sizeof(history), event_bank, 8 + 1 + 16) != BB_OK) {
    /* Handle invalid configuration. */
}

bb_sample_t sample = {
    .sensor = BB_SENSOR_0,
    .valid = 1,
    .timestamp_us = now_us,
    .accel_mg = {x_mg, y_mg, z_mg},
    .gyro_mdps = {gx_mdps, gy_mdps, gz_mdps},
};
(void)bb_ingest(&core, &sample);
(void)bb_tick(&core, now_us);

bb_job_t job;
if (bb_take_event(&core, &job) == BB_OK) {
    /* Write job.samples[0..job.count - 1] to storage, then release the lease. */
    (void)bb_complete(&core, job.token, saved_ok ? BB_COMPLETE_OK : BB_COMPLETE_FAIL);
}
```

## Verification

- **ESP32-S3 Firmware Build:** Compiles and links cleanly in ESP-IDF v5.4 (`esp32s3`, zero warnings).
- **Host Unit Tests (Normal + ASan/UBSan):**

```sh
cmake -S components/blackbox_core/tests -B /tmp/bb-core-normal \
  -DCMAKE_BUILD_TYPE=Debug -DBB_ENABLE_SANITIZERS=OFF
cmake --build /tmp/bb-core-normal --parallel
ctest --test-dir /tmp/bb-core-normal --output-on-failure --no-tests=error

cmake -S components/blackbox_core/tests -B /tmp/bb-core-asan \
  -DCMAKE_BUILD_TYPE=Debug -DBB_ENABLE_SANITIZERS=ON
cmake --build /tmp/bb-core-asan --parallel
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  ctest --test-dir /tmp/bb-core-asan --output-on-failure --no-tests=error
```
