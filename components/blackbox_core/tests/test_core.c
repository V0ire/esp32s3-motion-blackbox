/*
 * Host tests for blackbox_core using only the public header.
 */
#include "blackbox_core.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef NDEBUG
#error "host tests require active assertions"
#endif

#define HIST_RECORDS 12

static uint8_t g_history[HIST_RECORDS * sizeof(bb_sample_t)];
static bb_sample_t g_events[8];
static bb_core_t g_core;

static bb_config_t
base_cfg(void) {
    bb_config_t cfg;

    memset(&cfg, 0, sizeof(cfg));
    cfg.trigger_sensor = BB_SENSOR_0;
    cfg.high_mg = 1000;
    cfg.low_mg = 300;
    cfg.streak = 2;
    cfg.pre_count = 3;
    cfg.post_count = 2;
    cfg.max_post_us = 1000;
    return cfg;
}

static void
fresh(bb_config_t cfg) {
    memset(&g_core, 0, sizeof(g_core));
    assert(bb_core_init(&g_core, &cfg, g_history, sizeof(g_history), g_events, 8) == BB_OK);
}

static int
feed3(bb_core_sensor_id_t sensor, uint64_t ts, int32_t x) {
    bb_sample_t sample;

    memset(&sample, 0, sizeof(sample));
    sample.sensor = sensor;
    sample.valid = 1;
    sample.timestamp_us = ts;
    sample.accel_mg[0] = x;
    sample.accel_mg[1] = 0;
    sample.accel_mg[2] = 0;
    return bb_ingest(&g_core, &sample);
}

static void
test_init_validation(void) {
    bb_config_t cfg;
    bb_core_t local;
    bb_sample_t events[8];

    memset(&local, 0, sizeof(local));
    cfg = base_cfg();
    assert(bb_core_init(NULL, &cfg, g_history, sizeof(g_history), events, 8) == BB_ERR_ARG);
    assert(bb_core_init(&local, NULL, g_history, sizeof(g_history), events, 8) == BB_ERR_ARG);
    assert(bb_core_init(&local, &cfg, NULL, sizeof(g_history), events, 8) == BB_ERR_ARG);
    assert(bb_core_init(&local, &cfg, g_history, sizeof(g_history), NULL, 8) == BB_ERR_ARG);

    cfg = base_cfg();
    cfg.trigger_sensor = (bb_core_sensor_id_t)2;
    assert(bb_core_init(&local, &cfg, g_history, sizeof(g_history), events, 8) == BB_ERR_ARG);
    cfg = base_cfg();
    cfg.high_mg = 0;
    assert(bb_core_init(&local, &cfg, g_history, sizeof(g_history), events, 8) == BB_ERR_ARG);
    cfg = base_cfg();
    cfg.low_mg = cfg.high_mg;
    assert(bb_core_init(&local, &cfg, g_history, sizeof(g_history), events, 8) == BB_ERR_ARG);
    cfg = base_cfg();
    cfg.low_mg = -1;
    assert(bb_core_init(&local, &cfg, g_history, sizeof(g_history), events, 8) == BB_ERR_ARG);
    cfg = base_cfg();
    cfg.streak = 0;
    assert(bb_core_init(&local, &cfg, g_history, sizeof(g_history), events, 8) == BB_ERR_ARG);
    cfg = base_cfg();
    cfg.max_post_us = 0;
    assert(bb_core_init(&local, &cfg, g_history, sizeof(g_history), events, 8) == BB_ERR_ARG);
    cfg = base_cfg();
    cfg.pre_count = UINT32_MAX;
    assert(bb_core_init(&local, &cfg, g_history, sizeof(g_history), events, 8) == BB_ERR_ARG);

    /* pre + 1 + post = 6 records is the minimum event capacity. */
    cfg = base_cfg();
    assert(bb_core_init(&local, &cfg, g_history, sizeof(g_history), events, 5) == BB_ERR_ARG);

    /* History must hold pre_count + 1 records (the trigger is also stored). */
    cfg = base_cfg();
    assert(bb_core_init(&local, &cfg, g_history, 3 * sizeof(bb_sample_t) + 1, events, 8) == BB_ERR_ARG);

    /* Event memory may not alias the context. */
    cfg = base_cfg();
    assert(bb_core_init(&local, &cfg, g_history, sizeof(g_history), (bb_sample_t*)&local, 8) == BB_ERR_ARG);

    /* A live context cannot be reinitialized. */
    cfg = base_cfg();
    assert(bb_core_init(&local, &cfg, g_history, sizeof(g_history), events, 8) == BB_OK);
    assert(bb_core_init(&local, &cfg, g_history, sizeof(g_history), events, 8) == BB_ERR_ARG);
    assert(local.magic == 0x42425843u);
}

static void
test_full_event(void) {
    bb_job_t job;
    bb_status_t status;
    bb_job_t again;
    uint64_t expect_ts[6] = {2, 3, 4, 5, 6, 7};
    uint32_t i, pre;

    fresh(base_cfg());
    assert(feed3(BB_SENSOR_0, 1, 0) == BB_OK);
    assert(feed3(BB_SENSOR_0, 2, 0) == BB_OK);
    assert(feed3(BB_SENSOR_0, 3, 0) == BB_OK);
    assert(feed3(BB_SENSOR_0, 4, 1000) == BB_OK); /* streak 1 */
    assert(feed3(BB_SENSOR_0, 5, 1000) == BB_OK); /* streak 2 -> trigger */
    assert(g_core.state == BB_STATE_POST_CAPTURE);
    assert(feed3(BB_SENSOR_0, 6, 0) == BB_OK);
    assert(feed3(BB_SENSOR_1, 7, 0) == BB_OK); /* post records come from either source */
    assert(g_core.state == BB_STATE_EVENT_READY);

    assert(bb_take_event(&g_core, &job) == BB_OK);
    assert(g_core.state == BB_STATE_EVENT_LEASED);
    assert(job.count == 6);
    assert(job.pre_count == 3);
    assert(job.trigger_index == 3);
    assert(job.trigger_timestamp_us == 5);
    assert(job.token != 0);
    assert(job.early_history == 0);
    assert(job.timed_out == 0);
    assert(job.first_timestamp_us == 2);
    assert(job.last_timestamp_us == 7);
    for (i = 0; i < job.count; ++i) {
        assert(job.samples[i].timestamp_us == expect_ts[i]);
    }

    assert(bb_take_event(&g_core, &again) == BB_ERR_STATE);
    assert(bb_complete(&g_core, job.token + 1, BB_COMPLETE_OK) == BB_ERR_TOKEN);
    assert(g_core.state == BB_STATE_EVENT_LEASED);
    assert(bb_complete(&g_core, job.token, BB_COMPLETE_OK) == BB_OK);
    assert(g_core.state == BB_STATE_MONITORING);
    assert(bb_complete(&g_core, job.token, BB_COMPLETE_OK) == BB_ERR_STATE);

    status = bb_status(&g_core);
    assert(status.events_created == 1);
    assert(status.completed_ok == 1);
    assert(status.completed_fail == 0);
    assert(status.accepted_samples == 7);

    /* A later event uses the actual recent history. */
    assert(feed3(BB_SENSOR_0, 8, 300) == BB_OK); /* rearm */
    assert(feed3(BB_SENSOR_0, 9, 1000) == BB_OK);
    assert(feed3(BB_SENSOR_0, 10, 1000) == BB_OK);
    assert(g_core.state == BB_STATE_POST_CAPTURE);
    assert(feed3(BB_SENSOR_0, 11, 0) == BB_OK);
    assert(feed3(BB_SENSOR_0, 12, 0) == BB_OK);
    assert(bb_take_event(&g_core, &job) == BB_OK);
    pre = job.pre_count;
    assert(pre == 3);
    assert(job.samples[pre].timestamp_us == 10);
    assert(job.samples[0].timestamp_us == 7);
    assert(bb_complete(&g_core, job.token, BB_COMPLETE_FAIL) == BB_OK);
    assert(bb_status(&g_core).completed_fail == 1);
}

static void
test_zero_windows(void) {
    bb_config_t cfg;
    bb_job_t job;
    bb_core_t core;
    static uint8_t tiny_history[sizeof(bb_sample_t) + 1];
    static bb_sample_t tiny_events[1];

    cfg = base_cfg();
    cfg.pre_count = 0;
    cfg.post_count = 0;
    memset(&core, 0, sizeof(core));
    assert(bb_core_init(&core, &cfg, tiny_history, sizeof(tiny_history), tiny_events, 1) == BB_OK);
    { /* scoped: feed through the shared context helpers is unavailable here */
        bb_sample_t sample;
        memset(&sample, 0, sizeof(sample));
        sample.sensor = BB_SENSOR_0;
        sample.valid = 1;
        sample.accel_mg[0] = 1000;
        sample.accel_mg[1] = 0;
        sample.accel_mg[2] = 0;
        sample.timestamp_us = 1;
        assert(bb_ingest(&core, &sample) == BB_OK);
        sample.timestamp_us = 2;
        assert(bb_ingest(&core, &sample) == BB_OK);
    }
    assert(core.state == BB_STATE_EVENT_READY);
    assert(bb_take_event(&core, &job) == BB_OK);
    assert(job.count == 1);
    assert(job.pre_count == 0);
    assert(job.trigger_index == 0);
    assert(job.early_history == 0);
    assert(job.timed_out == 0);
    assert(bb_complete(&core, job.token, BB_COMPLETE_OK) == BB_OK);
}

static void
test_timeout(void) {
    bb_job_t job;
    bb_status_t status;

    /* Tick-only expiry terminates a capture when samples stop. */
    fresh(base_cfg());
    assert(feed3(BB_SENSOR_0, 1, 1000) == BB_OK);
    assert(feed3(BB_SENSOR_0, 2, 1000) == BB_OK); /* trigger, deadline 1002 */
    assert(g_core.state == BB_STATE_POST_CAPTURE);
    assert(bb_tick(&g_core, 1001) == BB_OK);
    assert(g_core.state == BB_STATE_POST_CAPTURE);
    assert(bb_tick(&g_core, 1002) == BB_OK);
    assert(g_core.state == BB_STATE_EVENT_READY);
    assert(bb_tick(&g_core, 5000) == BB_OK); /* ticks never release an event */
    assert(g_core.state == BB_STATE_EVENT_READY);
    assert(bb_take_event(&g_core, &job) == BB_OK);
    assert(job.timed_out == 1);
    assert(job.count == job.pre_count + 1);
    assert(job.count == 2);
    assert(bb_complete(&g_core, job.token, BB_COMPLETE_FAIL) == BB_OK);
    status = bb_status(&g_core);
    assert(status.completed_fail == 1);

    /* A sample at the deadline expires the event first and only joins history. */
    fresh(base_cfg());
    assert(feed3(BB_SENSOR_0, 1, 1000) == BB_OK);
    assert(feed3(BB_SENSOR_0, 2, 1000) == BB_OK);
    assert(bb_tick(&g_core, 1001) == BB_OK);
    assert(feed3(BB_SENSOR_0, 1002, 0) == BB_OK);
    assert(g_core.state == BB_STATE_EVENT_READY);
    assert(bb_take_event(&g_core, &job) == BB_OK);
    assert(job.timed_out == 1);
    assert(job.count == job.pre_count + 1);
    assert(bb_complete(&g_core, job.token, BB_COMPLETE_OK) == BB_OK);
}

static void
test_hysteresis_and_suppression(void) {
    bb_config_t cfg = base_cfg();
    bb_job_t job;
    bb_sample_t snapshot[8];
    bb_status_t status;

    cfg.post_count = 4;
    fresh(cfg);
    assert(feed3(BB_SENSOR_0, 1, 0) == BB_OK);
    assert(feed3(BB_SENSOR_0, 2, 0) == BB_OK);
    assert(feed3(BB_SENSOR_0, 3, 1000) == BB_OK); /* streak 1 */
    assert(feed3(BB_SENSOR_0, 4, 1000) == BB_OK); /* trigger */
    assert(g_core.state == BB_STATE_POST_CAPTURE);
    assert(feed3(BB_SENSOR_0, 5, 300) == BB_OK); /* exactly low -> rearm, post 1 */
    assert(feed3(BB_SENSOR_0, 6, 1000) == BB_OK);
    assert(feed3(BB_SENSOR_0, 7, 1000) == BB_OK); /* qualified while busy -> suppressed */
    assert(bb_status(&g_core).suppressed_triggers == 1);
    assert(feed3(BB_SENSOR_0, 8, 0) == BB_OK); /* post 4 -> ready */
    assert(g_core.state == BB_STATE_EVENT_READY);

    assert(bb_take_event(&g_core, &job) == BB_OK);
    assert(job.timed_out == 0);
    assert(job.count == 3 + 1 + 4);
    memcpy(snapshot, job.samples, job.count * sizeof(bb_sample_t));

    /* Leased data is immutable through samples, ticks and repeated suppression. */
    assert(feed3(BB_SENSOR_0, 9, 300) == BB_OK);
    assert(feed3(BB_SENSOR_0, 10, 1000) == BB_OK);
    assert(feed3(BB_SENSOR_0, 11, 1000) == BB_OK);
    assert(bb_status(&g_core).suppressed_triggers == 2);
    assert(bb_tick(&g_core, 11) == BB_OK);
    assert(g_core.state == BB_STATE_EVENT_LEASED);
    assert(memcmp(snapshot, job.samples, job.count * sizeof(bb_sample_t)) == 0);
    assert(bb_take_event(&g_core, &job) == BB_ERR_STATE);
    assert(bb_complete(&g_core, job.token, BB_COMPLETE_OK) == BB_OK);

    /* Next event prehistory contains the samples accepted while busy. */
    assert(feed3(BB_SENSOR_0, 12, 300) == BB_OK); /* rearm */
    assert(feed3(BB_SENSOR_0, 13, 1000) == BB_OK);
    assert(feed3(BB_SENSOR_0, 14, 1000) == BB_OK);
    assert(g_core.state == BB_STATE_POST_CAPTURE);
    assert(feed3(BB_SENSOR_0, 15, 0) == BB_OK);
    assert(feed3(BB_SENSOR_0, 16, 0) == BB_OK);
    assert(feed3(BB_SENSOR_0, 17, 0) == BB_OK);
    assert(feed3(BB_SENSOR_0, 18, 0) == BB_OK);
    assert(bb_take_event(&g_core, &job) == BB_OK);
    assert(job.pre_count == 3);
    assert(job.samples[0].timestamp_us == 11); /* t=11,12,13 precede trigger 14 */
    assert(job.samples[job.trigger_index].timestamp_us == 14);
    assert(bb_complete(&g_core, job.token, BB_COMPLETE_OK) == BB_OK);

    status = bb_status(&g_core);
    assert(status.suppressed_triggers == 2);
    assert(status.qualified_triggers == 4);
}

static void
test_ordering_and_rejects(void) {
    bb_sample_t sample;
    bb_status_t status;
    const bb_sample_t* alias;

    fresh(base_cfg());
    assert(feed3(BB_SENSOR_0, 10, 0) == BB_OK);
    assert(feed3(BB_SENSOR_1, 10, 0) == BB_OK); /* equal timestamps across IDs are fine */
    assert(feed3(BB_SENSOR_0, 10, 0) == BB_ERR_STALE);
    assert(feed3(BB_SENSOR_0, 9, 0) == BB_ERR_STALE);
    assert(feed3(BB_SENSOR_1, 5, 0) == BB_ERR_STALE); /* older than the latest accepted sample */

    sample = (bb_sample_t){BB_SENSOR_0, 0, 20, {1000, 0, 0}, {0, 0, 0}};
    assert(bb_ingest(&g_core, &sample) == BB_ERR_ARG); /* invalid sample cannot trigger */
    assert(g_core.state == BB_STATE_MONITORING);

    sample = (bb_sample_t){(bb_core_sensor_id_t)2, 1, 21, {0, 0, 0}, {0, 0, 0}};
    assert(bb_ingest(&g_core, &sample) == BB_ERR_ARG);

    assert(bb_tick(&g_core, 100) == BB_OK);
    assert(bb_tick(&g_core, 50) == BB_ERR_STALE);
    assert(feed3(BB_SENSOR_0, 99, 0) == BB_ERR_STALE);

    /* A sample object overlapping core-owned memory is rejected before copying. */
    alias = (const bb_sample_t*)g_events;
    assert(bb_ingest(&g_core, alias) == BB_ERR_ARG);
    alias = (const bb_sample_t*)&g_core;
    assert(bb_ingest(&g_core, alias) == BB_ERR_ARG);

    status = bb_status(&g_core);
    assert(status.rejected_samples >= 4);
    assert(status.qualified_triggers == 0);
}

static void
test_lease_and_completion(void) {
    bb_job_t job;

    fresh(base_cfg());
    assert(bb_complete(&g_core, 1, BB_COMPLETE_OK) == BB_ERR_STATE);
    assert(feed3(BB_SENSOR_0, 1, 1000) == BB_OK);
    assert(feed3(BB_SENSOR_0, 2, 1000) == BB_OK);
    assert(bb_tick(&g_core, 1002) == BB_OK);

    assert(bb_complete(&g_core, 0, BB_COMPLETE_OK) == BB_ERR_STATE);
    assert(bb_take_event(&g_core, &job) == BB_OK);
    assert(job.early_history == 1);
    assert(job.pre_count == 1);
    assert(bb_complete(&g_core, 0, BB_COMPLETE_OK) == BB_ERR_TOKEN);
    assert(bb_complete(&g_core, job.token, (bb_completion_t)99) == BB_ERR_ARG);
    assert(bb_complete(&g_core, job.token + 7, BB_COMPLETE_FAIL) == BB_ERR_TOKEN);
    assert(g_core.state == BB_STATE_EVENT_LEASED);
    assert(bb_complete(&g_core, job.token, BB_COMPLETE_OK) == BB_OK);
    assert(g_core.state == BB_STATE_MONITORING);
    assert(bb_complete(&g_core, job.token, BB_COMPLETE_OK) == BB_ERR_STATE);
    assert(bb_take_event(&g_core, &job) == BB_ERR_STATE);
}

static void
test_token_exhaustion(void) {
    bb_job_t job;
    bb_status_t status;

    fresh(base_cfg());
    g_core.next_token = UINT64_MAX - 1;

    assert(feed3(BB_SENSOR_0, 1, 1000) == BB_OK);
    assert(feed3(BB_SENSOR_0, 2, 1000) == BB_OK);
    assert(bb_tick(&g_core, 1002) == BB_OK);
    assert(bb_take_event(&g_core, &job) == BB_OK);
    assert(job.token == UINT64_MAX - 1);
    assert(bb_complete(&g_core, job.token, BB_COMPLETE_OK) == BB_OK);

    assert(feed3(BB_SENSOR_0, 1003, 300) == BB_OK);
    assert(feed3(BB_SENSOR_0, 1004, 1000) == BB_OK);
    assert(feed3(BB_SENSOR_0, 1005, 1000) == BB_OK);
    assert(bb_tick(&g_core, 2005) == BB_OK);
    assert(bb_take_event(&g_core, &job) == BB_OK);
    assert(job.token == UINT64_MAX);
    assert(bb_complete(&g_core, job.token, BB_COMPLETE_OK) == BB_OK);

    /* Exhausted: further qualified triggers are refused, history continues. */
    assert(feed3(BB_SENSOR_0, 2006, 300) == BB_OK);
    assert(feed3(BB_SENSOR_0, 2007, 1000) == BB_OK);
    assert(feed3(BB_SENSOR_0, 2008, 1000) == BB_OK);
    status = bb_status(&g_core);
    assert(status.token_exhausted == 1);
    assert(status.state == BB_STATE_MONITORING);
    assert(status.events_created == 2);
    assert(status.suppressed_triggers >= 1);
    assert(status.accepted_samples == 8);
}

static void
test_deadline_overflow(void) {
    bb_config_t cfg = base_cfg();
    bb_job_t job;
    bb_status_t status;

    cfg.max_post_us = UINT64_MAX;
    fresh(cfg);
    assert(feed3(BB_SENSOR_0, 1, 1000) == BB_OK);
    assert(feed3(BB_SENSOR_0, 2, 1000) == BB_OK); /* deadline would overflow */
    status = bb_status(&g_core);
    assert(status.events_created == 0);
    assert(status.suppressed_triggers == 1);
    assert(status.state == BB_STATE_MONITORING);

    g_core.cfg.max_post_us = 1000;
    assert(feed3(BB_SENSOR_0, 3, 300) == BB_OK);
    assert(feed3(BB_SENSOR_0, 4, 1000) == BB_OK);
    assert(feed3(BB_SENSOR_0, 5, 1000) == BB_OK);
    assert(bb_tick(&g_core, 1005) == BB_OK);
    assert(bb_take_event(&g_core, &job) == BB_OK);
    assert(job.token == 1); /* the refused transition did not consume a token */
    assert(bb_complete(&g_core, job.token, BB_COMPLETE_OK) == BB_OK);
}

static void
test_rejected_selected_sample_breaks_streak(void) {
    bb_sample_t invalid;

    fresh(base_cfg());
    assert(feed3(BB_SENSOR_0, 1, 1000) == BB_OK); /* streak 1 */
    assert(feed3(BB_SENSOR_0, 0, 1000) == BB_ERR_STALE); /* stale selected input resets it */
    assert(feed3(BB_SENSOR_0, 2, 1000) == BB_OK); /* streak 1 again */
    assert(g_core.state == BB_STATE_MONITORING);

    invalid = (bb_sample_t){BB_SENSOR_0, 0, 3, {1000, 0, 0}, {0, 0, 0}};
    assert(bb_ingest(&g_core, &invalid) == BB_ERR_ARG); /* invalid selected input resets it */
    assert(feed3(BB_SENSOR_0, 4, 1000) == BB_OK);
    assert(g_core.state == BB_STATE_MONITORING);
    assert(feed3(BB_SENSOR_0, 5, 1000) == BB_OK); /* two consecutive -> trigger */
    assert(g_core.state == BB_STATE_POST_CAPTURE);
}

static void
test_saturation(void) {
    bb_status_t status;

    fresh(base_cfg());
    g_core.accepted_samples = UINT64_MAX;
    g_core.qualified_triggers = UINT64_MAX;
    assert(feed3(BB_SENSOR_0, 1, 1000) == BB_OK);
    assert(feed3(BB_SENSOR_0, 2, 1000) == BB_OK);
    status = bb_status(&g_core);
    assert(status.accepted_samples == UINT64_MAX);
    assert(status.qualified_triggers == UINT64_MAX);
}

int
main(void) {
    test_init_validation();
    test_full_event();
    test_zero_windows();
    test_timeout();
    test_hysteresis_and_suppression();
    test_ordering_and_rejects();
    test_lease_and_completion();
    test_token_exhaustion();
    test_deadline_overflow();
    test_rejected_selected_sample_breaks_streak();
    test_saturation();
    printf("blackbox core tests passed\n");
    return 0;
}
