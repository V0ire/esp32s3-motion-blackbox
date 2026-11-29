/**
 * \file            blackbox_core.c
 * \brief           Bounded motion-event capture core implementation.
 */
#include "blackbox_core.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define BB_MAGIC 0x42425843u /* "BBXC" */

/** 1 when the two spans overlap or their endpoints cannot be represented. */
static int
spans_overlap(const void* a, size_t a_len, const void* b, size_t b_len) {
    uintptr_t a_addr, b_addr;

    if (a == NULL || b == NULL || a_len == 0 || b_len == 0) {
        return 0;
    }
    a_addr = (uintptr_t)a;
    b_addr = (uintptr_t)b;
    if (a_addr > UINTPTR_MAX - a_len || b_addr > UINTPTR_MAX - b_len) {
        return 1;
    }
    return a_addr < b_addr + b_len && b_addr < a_addr + a_len;
}

static void
bump_saturating(uint64_t* value) {
    if (*value != UINT64_MAX) {
        ++*value;
    }
}

/** Squared magnitude; each axis is promoted before multiplication. */
static uint64_t
magnitude_sq(const int32_t accel_mg[3]) {
    int64_t x = accel_mg[0], y = accel_mg[1], z = accel_mg[2];

    if (x < 0) {
        x = -x;
    }
    if (y < 0) {
        y = -y;
    }
    if (z < 0) {
        z = -z;
    }
    return (uint64_t)x * (uint64_t)x + (uint64_t)y * (uint64_t)y + (uint64_t)z * (uint64_t)z;
}

static size_t
event_span_bytes(const bb_core_t* core) {
    return (size_t)core->event_capacity * sizeof(bb_sample_t);
}

static void
finalize_timeout(bb_core_t* core) {
    core->event_timed_out = 1;
    core->state = BB_STATE_EVENT_READY;
}

static void
start_event(bb_core_t* core, const bb_sample_t* trigger) {
    uint32_t available, pre_avail, total;
    bb_sample_t* bank = core->event_buf;
    uint64_t token;

    if (core->token_exhausted) {
        bump_saturating(&core->suppressed_triggers);
        return;
    }
    if (core->cfg.post_count > 0 && trigger->timestamp_us > UINT64_MAX - core->cfg.max_post_us) {
        /* Nonrepresentable deadline: refuse this transition, keep monitoring. */
        bump_saturating(&core->suppressed_triggers);
        return;
    }

    token = core->next_token;
    if (token == UINT64_MAX) {
        core->token_exhausted = 1;
    } else {
        core->next_token = token + 1;
    }

    /* History already holds the trigger as its newest record. */
    available = (uint32_t)(lwrb_get_full(&core->history) / sizeof(bb_sample_t));
    pre_avail = available > 0 ? available - 1 : 0;
    if (pre_avail > core->cfg.pre_count) {
        pre_avail = core->cfg.pre_count;
    }
    if (pre_avail > 0) {
        lwrb_sz_t skip = (lwrb_sz_t)(available - 1 - pre_avail) * sizeof(bb_sample_t);
        (void)lwrb_peek(&core->history, skip, bank, (lwrb_sz_t)pre_avail * sizeof(bb_sample_t));
    }
    total = pre_avail + 1 + core->cfg.post_count; /* validated at init */
    if (total > core->event_capacity) {
        bump_saturating(&core->suppressed_triggers);
        return;
    }
    bank[pre_avail] = *trigger;

    core->pre_len = pre_avail;
    core->trigger_index = pre_avail;
    core->trigger_ts = trigger->timestamp_us;
    core->event_early = pre_avail < core->cfg.pre_count;
    core->event_timed_out = 0;
    core->event_token = token;
    core->post_filled = 0;
    core->post_target = core->cfg.post_count;
    bump_saturating(&core->events_created);

    if (core->post_target == 0) {
        core->deadline_us = trigger->timestamp_us;
        core->state = BB_STATE_EVENT_READY;
    } else {
        core->deadline_us = trigger->timestamp_us + core->cfg.max_post_us;
        core->state = BB_STATE_POST_CAPTURE;
    }
}

static int
validate_span(const void* ptr, size_t len) {
    return ptr != NULL && len != 0 && (uintptr_t)ptr <= UINTPTR_MAX - len;
}

int
bb_core_init(bb_core_t* core, const bb_config_t* cfg, uint8_t* history_mem, uint32_t history_size,
             bb_sample_t* event_mem, uint32_t event_capacity) {
    uint64_t total, hist_records;

    if (core == NULL || cfg == NULL || history_mem == NULL || event_mem == NULL) {
        return BB_ERR_ARG;
    }
    if (core->magic == BB_MAGIC) {
        return BB_ERR_ARG; /* live context: never erase an outstanding lease */
    }
    if (cfg->trigger_sensor != BB_SENSOR_0 && cfg->trigger_sensor != BB_SENSOR_1) {
        return BB_ERR_ARG;
    }
    if (cfg->high_mg <= 0 || cfg->low_mg < 0 || cfg->low_mg >= cfg->high_mg) {
        return BB_ERR_ARG;
    }
    if (cfg->streak == 0) {
        return BB_ERR_ARG;
    }
    if (cfg->post_count > 0 && cfg->max_post_us == 0) {
        return BB_ERR_ARG;
    }
    total = (uint64_t)cfg->pre_count + 1u + (uint64_t)cfg->post_count;
    if (total > UINT32_MAX || total > event_capacity) {
        return BB_ERR_ARG;
    }
    if (history_size < 2) {
        return BB_ERR_ARG;
    }
    hist_records = (uint64_t)(history_size - 1) / sizeof(bb_sample_t);
    if (hist_records < (uint64_t)cfg->pre_count + 1u) {
        return BB_ERR_ARG;
    }
    if ((uint64_t)event_capacity * sizeof(bb_sample_t) > UINTPTR_MAX) {
        return BB_ERR_ARG;
    }
    if (!validate_span(history_mem, history_size) ||
        !validate_span(event_mem, (size_t)event_capacity * sizeof(bb_sample_t))) {
        return BB_ERR_ARG;
    }
    if (spans_overlap(core, sizeof(*core), cfg, sizeof(*cfg)) ||
        spans_overlap(core, sizeof(*core), history_mem, history_size) ||
        spans_overlap(core, sizeof(*core), event_mem, (size_t)event_capacity * sizeof(bb_sample_t)) ||
        spans_overlap(cfg, sizeof(*cfg), history_mem, history_size) ||
        spans_overlap(cfg, sizeof(*cfg), event_mem, (size_t)event_capacity * sizeof(bb_sample_t)) ||
        spans_overlap(history_mem, history_size, event_mem,
                      (size_t)event_capacity * sizeof(bb_sample_t))) {
        return BB_ERR_ARG;
    }

    memset(core, 0, sizeof(*core));
    core->cfg = *cfg;
    core->event_buf = event_mem;
    core->event_capacity = event_capacity;
    core->state = BB_STATE_MONITORING;
    core->armed = 1;
    core->next_token = 1;
    if (!lwrb_init(&core->history, history_mem, history_size)) {
        core->magic = 0;
        return BB_ERR_ARG;
    }
    core->magic = BB_MAGIC;
    return BB_OK;
}

int
bb_ingest(bb_core_t* core, const bb_sample_t* sample) {
    lwrb_record_overwrite_t ring;
    uint64_t mag_sq = 0, high_sq, low_sq;

    if (core == NULL || core->magic != BB_MAGIC || sample == NULL) {
        return BB_ERR_ARG;
    }
    if (spans_overlap(sample, sizeof(*sample), core, sizeof(*core)) ||
        spans_overlap(sample, sizeof(*sample), core->history.buff, (size_t)core->history.size) ||
        spans_overlap(sample, sizeof(*sample), core->event_buf, event_span_bytes(core))) {
        return BB_ERR_ARG;
    }
    if (sample->sensor != BB_SENSOR_0 && sample->sensor != BB_SENSOR_1) {
        bump_saturating(&core->rejected_samples);
        return BB_ERR_ARG;
    }
    if (!sample->valid) {
        if (sample->sensor == core->cfg.trigger_sensor) {
            core->streak = 0; /* rejected selected-source input breaks qualification */
        }
        bump_saturating(&core->rejected_samples);
        return BB_ERR_ARG;
    }

    /* Expiration is processed before a sample at or after the deadline. */
    if (core->state == BB_STATE_POST_CAPTURE && sample->timestamp_us >= core->deadline_us) {
        finalize_timeout(core);
    }

    if (sample->timestamp_us < core->last_tick_us || sample->timestamp_us < core->latest_ts ||
        (core->have_ts[sample->sensor] && sample->timestamp_us <= core->last_ts[sample->sensor])) {
        if (sample->sensor == core->cfg.trigger_sensor) {
            core->streak = 0; /* rejected selected-source input breaks qualification */
        }
        bump_saturating(&core->rejected_samples);
        return BB_ERR_STALE;
    }

    ring = lwrb_overwrite_records(&core->history, sample, sizeof(*sample), 1);
    if (!ring.success) {
        return BB_ERR_ARG; /* capacity was validated at init; defensive only */
    }
    core->last_ts[sample->sensor] = sample->timestamp_us;
    core->latest_ts = sample->timestamp_us;
    core->have_ts[sample->sensor] = 1;
    bump_saturating(&core->accepted_samples);

    if (core->state == BB_STATE_POST_CAPTURE && core->post_filled < core->post_target) {
        core->event_buf[core->pre_len + 1 + core->post_filled] = *sample;
        ++core->post_filled;
        if (core->post_filled == core->post_target) {
            core->state = BB_STATE_EVENT_READY;
        }
    }

    if (sample->sensor != core->cfg.trigger_sensor) {
        return BB_OK;
    }

    high_sq = (uint64_t)((int64_t)core->cfg.high_mg * core->cfg.high_mg);
    low_sq = (uint64_t)((int64_t)core->cfg.low_mg * core->cfg.low_mg);
    mag_sq = magnitude_sq(sample->accel_mg);

    if (mag_sq >= high_sq) {
        ++core->streak;
    } else {
        core->streak = 0;
    }
    if (core->armed && core->streak >= core->cfg.streak) {
        core->armed = 0;
        bump_saturating(&core->qualified_triggers);
        if (core->state != BB_STATE_MONITORING) {
            bump_saturating(&core->suppressed_triggers); /* no queue, no deadline extension */
        } else {
            start_event(core, sample);
        }
    }
    if (mag_sq <= low_sq) {
        core->armed = 1; /* rearm, including while busy */
    }
    return BB_OK;
}

int
bb_tick(bb_core_t* core, uint64_t now_us) {
    if (core == NULL || core->magic != BB_MAGIC) {
        return BB_ERR_ARG;
    }
    if (now_us < core->last_tick_us) {
        return BB_ERR_STALE;
    }
    core->last_tick_us = now_us;
    if (core->state == BB_STATE_POST_CAPTURE && now_us >= core->deadline_us) {
        finalize_timeout(core);
    }
    return BB_OK;
}

int
bb_take_event(bb_core_t* core, bb_job_t* job) {
    if (core == NULL || core->magic != BB_MAGIC || job == NULL) {
        return BB_ERR_ARG;
    }
    if (core->state != BB_STATE_EVENT_READY) {
        return BB_ERR_STATE;
    }
    job->samples = core->event_buf;
    job->count = core->pre_len + 1 + core->post_filled;
    job->pre_count = core->pre_len;
    job->trigger_index = core->trigger_index;
    job->trigger_timestamp_us = core->trigger_ts;
    job->first_timestamp_us = core->event_buf[0].timestamp_us;
    job->last_timestamp_us = core->event_buf[job->count - 1].timestamp_us;
    job->token = core->event_token;
    job->early_history = core->event_early;
    job->timed_out = core->event_timed_out;
    core->state = BB_STATE_EVENT_LEASED;
    return BB_OK;
}

int
bb_complete(bb_core_t* core, uint64_t token, bb_completion_t result) {
    if (core == NULL || core->magic != BB_MAGIC ||
        (result != BB_COMPLETE_OK && result != BB_COMPLETE_FAIL)) {
        return BB_ERR_ARG;
    }
    if (core->state != BB_STATE_EVENT_LEASED) {
        return BB_ERR_STATE;
    }
    if (token == 0 || token != core->event_token) {
        return BB_ERR_TOKEN;
    }
    if (result == BB_COMPLETE_OK) {
        bump_saturating(&core->completed_ok);
    } else {
        bump_saturating(&core->completed_fail);
    }
    core->state = BB_STATE_MONITORING;
    core->event_token = 0;
    return BB_OK;
}

bb_status_t
bb_status(const bb_core_t* core) {
    bb_status_t status;

    memset(&status, 0, sizeof(status));
    if (core == NULL || core->magic != BB_MAGIC) {
        return status;
    }
    status.state = core->state;
    status.armed = core->armed;
    status.token_exhausted = core->token_exhausted;
    status.accepted_samples = core->accepted_samples;
    status.rejected_samples = core->rejected_samples;
    status.qualified_triggers = core->qualified_triggers;
    status.suppressed_triggers = core->suppressed_triggers;
    status.events_created = core->events_created;
    status.completed_ok = core->completed_ok;
    status.completed_fail = core->completed_fail;
    return status;
}
