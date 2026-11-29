# blackbox_core

Student 5's bounded event-capture core for the Embedded Event Black Box. Portable
C11, allocation-free, single owner, no drivers or RTOS calls. It keeps a rolling
history of motion samples, captures one finite pre/trigger/post event on a
threshold crossing, and hands that event out as immutable data until the storage
consumer reports completion.

The rolling history is stored in a pinned LwRB ring modified to retain whole
fixed-size records. See `UPSTREAM.md` for provenance and the exact change.

## Ownership and memory

The caller owns everything:

- one `bb_core_t` that is zero-initialized before `bb_core_init`;
- one byte buffer for history (`history_size` bytes);
- one `bb_sample_t` buffer for the single event bank (`event_capacity` records);
- one owner (task) that calls the API; the core promises no thread safety.

The four spans (context, config, history, event) must be live, readable/writable
and pairwise disjoint. `bb_core_init` rejects overlaps and invalid sizes without
touching caller memory. Reinitializing a live context is refused, so an
outstanding lease cannot be erased.

Sizing on the host toolchain used for verification (LP64): `sizeof(bb_sample_t)` is 32 bytes.
Other ABIs may differ, so compute sizes with the target compiler. History needs at least
`pre_count + 1` records (`pre_count + 1` whole records plus one LwRB sentinel
byte, so `history_size >= (pre_count + 1) * 32 + 1`; extra bytes are rounded down
to whole records). The event bank needs `pre_count + 1 + post_count` records.
`sizeof(bb_core_t)` is 256 bytes there and is not a fixed cross-ABI constant.

## Units and configuration

| Field | Unit | Meaning |
|---|---|---|
| `bb_sample_t.timestamp_us` | microseconds | monotonic owner clock |
| `bb_sample_t.accel_mg` | milli-g | per-axis acceleration |
| `bb_config_t.high_mg` | milli-g | magnitude that counts toward qualification |
| `bb_config_t.low_mg` | milli-g | magnitude at or below which the detector rearms |
| `bb_config_t.streak` | samples | consecutive at/above-`high_mg` selected-source samples required |
| `bb_config_t.pre_count` / `post_count` | records | window sizes, **not** seconds |
| `bb_config_t.max_post_us` | microseconds | post-capture deadline, required when `post_count > 0` |

`0 <= low_mg < high_mg`, `streak >= 1`, and the trigger sensor is `BB_SENSOR_0`
or `BB_SENSOR_1`. Both sensors are stored in history; only the configured one
advances or resets the qualification streak.

## Behaviour

- Timestamps must be non-decreasing across accepted samples and strictly
  increasing per sensor; two sensors may share a timestamp. A sample older than
  the latest accepted sample or the last `bb_tick` value is rejected as
  `BB_ERR_STALE`.
- Sample validity, sensor ID and memory aliasing are checked before any state
  change. Invalid, stale and out-of-range samples bump the rejected counter; an
  invalid or stale sample from the trigger sensor also breaks the qualification
  streak (it never rearms).
- States: `MONITORING`, `POST_CAPTURE`, `EVENT_READY`, `EVENT_LEASED`.
- At/above `high_mg` for `streak` consecutive selected samples the detector
  qualifies and disarms. The event takes up to `pre_count` records already in
  history, the trigger exactly once, then the next accepted records from either
  sensor as post samples.
- `post_count == 0` becomes ready immediately. Otherwise the capture ends at
  `trigger_timestamp_us + max_post_us`; `bb_tick` at or past the deadline makes
  the event ready with `timed_out` set and the records actually captured. A
  sample at or after the deadline expires the event first and only joins history.
  The owner must keep ticking; ticks never release a ready or leased event.
- Only an accepted selected-source magnitude at or below `low_mg` rearms.
  Qualifying while an event is capturing, ready or leased increments
  `suppressed_triggers`; it never queues a second event or extends the deadline.
- `bb_take_event` succeeds once from `EVENT_READY` and returns a const sample
  pointer, count and token. Until `bb_complete` reports that exact token with
  `BB_COMPLETE_OK` or `BB_COMPLETE_FAIL`, the data stays immutable. Completion
  counters describe the consumer's report, not proven SD persistence.
  Tokens increase and never repeat; when the token space is exhausted, new
  events are refused (`token_exhausted`) while history continues.
- Sample objects that overlap core-owned memory are rejected before copying.

A missing or frozen sensor cannot leave a capture open forever: the deadline
expires on `bb_tick` even when no valid sample arrives.

## Usage

```c
#include "blackbox_core.h"

static bb_core_t core;
static uint8_t history[(8 + 1) * sizeof(bb_sample_t) + 1];
static bb_sample_t event_bank[8 + 1 + 16];

/* core must be zero-initialized; static storage is */
bb_config_t cfg = {
    .trigger_sensor = BB_SENSOR_0,
    .high_mg = 1200,
    .low_mg = 400,
    .streak = 3,
    .pre_count = 8,
    .post_count = 16,
    .max_post_us = 2000000,
};

if (bb_core_init(&core, &cfg, history, sizeof(history), event_bank, 8 + 1 + 16) != BB_OK) { /* bad config */ }

bb_sample_t sample = {
    .sensor = BB_SENSOR_0, .valid = 1, .timestamp_us = now_us,
    .accel_mg = {x_mg, y_mg, z_mg},
};
(void)bb_ingest(&core, &sample);   /* every sample, from either sensor */
(void)bb_tick(&core, now_us);      /* keep the owner clock moving */

bb_job_t job;
if (bb_take_event(&core, &job) == BB_OK) {
    /* hand job.samples[0..job.count) to storage, then */
    (void)bb_complete(&core, job.token, saved_ok ? BB_COMPLETE_OK : BB_COMPLETE_FAIL);
}
```

A trigger copies up to `pre_count` history records into the event bank in one
bounded step. Measure that cost at the real acquisition rate before relying on
it; no device timing is claimed here.

## ESP-IDF integration

`CMakeLists.txt` registers only this component (three C files, public
`include/` and `vendor/lwrb/include/`) with C11. There is no application, sdkconfig
or component-manager manifest. The registration syntax follows the ESP-IDF 5.x
docs, but no target build has been run.

## Host tests

```sh
cmake -S components/blackbox_core/tests -B /tmp/opencode/blackbox-core-normal \
  -DCMAKE_BUILD_TYPE=Debug -DBB_ENABLE_SANITIZERS=OFF
cmake --build /tmp/opencode/blackbox-core-normal --parallel 2
ctest --test-dir /tmp/opencode/blackbox-core-normal --output-on-failure --no-tests=error

cmake -S components/blackbox_core/tests -B /tmp/opencode/blackbox-core-sanitize \
  -DCMAKE_BUILD_TYPE=Debug -DBB_ENABLE_SANITIZERS=ON
cmake --build /tmp/opencode/blackbox-core-sanitize --parallel 2
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  ctest --test-dir /tmp/opencode/blackbox-core-sanitize --output-on-failure --no-tests=error
```

The original-source baseline that demonstrates the byte-policy failure is
reproduced in `UPSTREAM.md`.

## Limits

Host-tested only. No ESP32 build, timing, memory measurement on target, electrical
validation, sensor synchronization, SD durability or power-loss claim, calibrated
crash detection, full-device integration or lecturer acceptance. Cross-owner
semantics remain provisional assumptions.
