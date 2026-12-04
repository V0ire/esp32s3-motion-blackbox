/**
 * \file            blackbox_core.h
 * \brief           Bounded motion-event capture core for the Embedded Event Black Box.
 *
 * Single-owner, allocation-free C11 core. The caller supplies one zero-initialized
 * bb_core_t, one byte buffer for rolling history and one record buffer for the
 * single event bank. No drivers, tasks, I/O or heap use here.
 */
#ifndef BLACKBOX_CORE_H
#define BLACKBOX_CORE_H

#include <stdint.h>

#include "lwrb/lwrb.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Sensor identities retained in history. Exactly one is the trigger source. */
typedef enum {
    BB_SENSOR_0 = 0,
    BB_SENSOR_1 = 1,
    BB_SENSOR_COUNT = 2
} bb_core_sensor_id_t;

/** One sample. Accel is in milli-g, gyro is in milli-deg/s, timestamp is in us (40 B aligned). */
typedef struct {
    bb_core_sensor_id_t sensor;
    uint8_t valid;         /**< 1 = acceleration is usable; invalid samples never trigger */
    uint64_t timestamp_us; /**< monotonic microseconds from the owner's clock */
    int32_t accel_mg[3];
    int32_t gyro_mdps[3];  /**< angular rate in milli-deg/s (0 for accel-only sensors) */
} bb_sample_t;

/** Capture thresholds. Windows are record counts, not seconds. */
typedef struct {
    bb_core_sensor_id_t trigger_sensor;
    int32_t high_mg;    /**< magnitude that qualifies, with streak */
    int32_t low_mg;     /**< magnitude that rearms, 0 <= low < high */
    uint32_t streak;    /**< consecutive selected-source samples at/above high, >= 1 */
    uint32_t pre_count; /**< history records retained before the trigger */
    uint32_t post_count;/**< records retained after the trigger */
    uint64_t max_post_us; /**< required > 0 when post_count > 0 */
} bb_config_t;

typedef enum {
    BB_STATE_MONITORING = 0,
    BB_STATE_POST_CAPTURE = 1,
    BB_STATE_EVENT_READY = 2,
    BB_STATE_EVENT_LEASED = 3
} bb_state_t;

typedef enum {
    BB_OK = 0,
    BB_ERR_ARG = -1,
    BB_ERR_STATE = -2,
    BB_ERR_STALE = -3,
    BB_ERR_TOKEN = -4
} bb_err_t;

/** Terminal report from the external storage consumer; not proof of persistence. */
typedef enum {
    BB_COMPLETE_OK = 1,
    BB_COMPLETE_FAIL = 2
} bb_completion_t;

/** Immutable event handed to the consumer. Samples stay valid until bb_complete. */
typedef struct {
    const bb_sample_t* samples;
    uint32_t count;
    uint32_t pre_count;
    uint32_t trigger_index;
    uint64_t trigger_timestamp_us;
    uint64_t first_timestamp_us;
    uint64_t last_timestamp_us;
    uint64_t token;
    uint8_t early_history; /**< 1 when fewer than pre_count records existed */
    uint8_t timed_out;     /**< 1 when the post window ended on the deadline */
} bb_job_t;

typedef struct {
    bb_state_t state;
    uint8_t armed;
    uint8_t token_exhausted;
    uint64_t accepted_samples;
    uint64_t rejected_samples;
    uint64_t qualified_triggers;
    uint64_t suppressed_triggers;
    uint64_t events_created;
    uint64_t completed_ok;
    uint64_t completed_fail;
} bb_status_t;

/** Caller-owned, zero-initialized context. Transparent so callers can size memory. */
typedef struct {
    uint32_t magic;
    bb_config_t cfg;
    lwrb_t history;
    bb_sample_t* event_buf;
    uint32_t event_capacity;
    bb_state_t state;
    uint8_t armed;
    uint8_t token_exhausted;
    uint32_t streak;
    uint64_t last_tick_us;
    uint64_t latest_ts;
    uint64_t last_ts[BB_SENSOR_COUNT];
    uint8_t have_ts[BB_SENSOR_COUNT];
    uint32_t pre_len;
    uint32_t post_filled;
    uint32_t post_target;
    uint64_t deadline_us;
    uint64_t event_token;
    uint64_t trigger_ts;
    uint32_t trigger_index;
    uint8_t event_early;
    uint8_t event_timed_out;
    uint64_t next_token;
    uint64_t accepted_samples;
    uint64_t rejected_samples;
    uint64_t qualified_triggers;
    uint64_t suppressed_triggers;
    uint64_t events_created;
    uint64_t completed_ok;
    uint64_t completed_fail;
} bb_core_t;

/**
 * Initialize a zero-initialized context. All four memory spans must be live,
 * writable/readable and pairwise disjoint for the lifetime of the core.
 * Returns BB_OK or BB_ERR_ARG without modifying caller memory on failure.
 * (Named bb_core_init to avoid colliding with Espressif libphy.a's bb_init.)
 */
int bb_core_init(bb_core_t* core, const bb_config_t* cfg, uint8_t* history_mem, uint32_t history_size,
                 bb_sample_t* event_mem, uint32_t event_capacity);

/** Offer one sample. BB_OK on acceptance, BB_ERR_STALE/BB_ERR_ARG otherwise. */
int bb_ingest(bb_core_t* core, const bb_sample_t* sample);

/**
 * Advance the owner clock. Expires a post window at its deadline. The owner must
 * keep ticking; ticks never release a ready or leased event.
 */
int bb_tick(bb_core_t* core, uint64_t now_us);

/** Take the ready event exactly once. Data is const until bb_complete. */
int bb_take_event(bb_core_t* core, bb_job_t* job);

/** Report the exact leased token with BB_COMPLETE_OK or BB_COMPLETE_FAIL. */
int bb_complete(bb_core_t* core, uint64_t token, bb_completion_t result);

/** Copy of the current diagnostics. */
bb_status_t bb_status(const bb_core_t* core);

#ifdef __cplusplus
}
#endif

#endif /* BLACKBOX_CORE_H */
