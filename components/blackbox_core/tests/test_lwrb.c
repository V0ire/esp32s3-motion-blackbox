/*
 * Host tests for the pinned LwRB record-overwrite modification.
 *
 * Built three ways by the test CMakeLists (or by hand):
 *   -DBB_TEST_ORIGINAL + -DLWRB_DEV  against the untouched pin: must exit 2,
 *       because the original byte policy keeps a 9-byte suffix instead of
 *       the newest two whole 4-byte records.
 *   plain build: record API, boundary and reference-model checks.
 *   -DLWRB_DEV: legacy byte-overwrite regressions.
 */
#include "lwrb/lwrb.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef NDEBUG
#error "host tests require active assertions"
#endif

#if !defined(LWRB_DISABLE_ATOMIC) && !defined(BB_TEST_ORIGINAL)
#include <stdatomic.h>
#endif

#define REC 4

#if defined(BB_TEST_ORIGINAL)

int
main(void) {
#if !defined(LWRB_DEV)
#error "the baseline fixture needs the original development gate enabled"
#endif
    uint8_t mem[10], in[12], out[9];
    lwrb_t rb;
    lwrb_sz_t n;

    memset(in, 0xA4, 4);
    memset(in + 4, 0xB4, 4);
    memset(in + 8, 0xC4, 4);
    memset(out, 0, sizeof(out));
    assert(lwrb_init(&rb, mem, sizeof(mem)));
    n = lwrb_overwrite(&rb, in, sizeof(in));
    assert(n == sizeof(in));
    n = lwrb_peek(&rb, 0, out, sizeof(out));
    printf("original policy retained %lu bytes:", (unsigned long)n);
    for (lwrb_sz_t i = 0; i < n; ++i) {
        printf(" %02X", out[i]);
    }
    printf("\n");

    /* The required record policy keeps exactly the newest two records (B, C). */
    if (n == 9 && out[0] == 0xA4 && out[1] == 0xB4 && out[4] == 0xB4 && out[5] == 0xC4 && out[8] == 0xC4) {
        printf("BASELINE: original byte policy keeps a 9-byte suffix (one stray A-prefix byte), "
               "not the newest 2 whole 4-byte records\n");
        return 2;
    }
    printf("BASELINE UNEXPECTED: fixture did not reproduce the byte-policy mismatch\n");
    return 1;
}

#else /* modified source */

static void
make_record(uint8_t* dst, uint32_t id) {
    memset(dst, (int)(0x11u + id * 7u), REC);
}

static void
make_id_record(uint8_t* dst, uint32_t id) {
    memcpy(dst, &id, sizeof(id));
}

static int
peeked_equals(lwrb_t* rb, const uint8_t* expect, lwrb_sz_t len) {
    uint8_t tmp[128];

    if (len == 0) {
        return 1;
    }
    if (len > sizeof(tmp)) {
        return 0;
    }
    if (lwrb_peek(rb, 0, tmp, len) != len) {
        return 0;
    }
    return memcmp(tmp, expect, len) == 0;
}

static void
force_w_ptr(lwrb_t* rb, lwrb_sz_t v) {
#ifdef LWRB_DISABLE_ATOMIC
    rb->w_ptr = v;
#else
    atomic_store_explicit(&rb->w_ptr, v, memory_order_relaxed);
#endif
}

static void
test_fixture(void) {
    uint8_t mem[10], in[3 * REC];
    lwrb_t rb;
    lwrb_record_overwrite_t res;

    make_record(in, 0);
    make_record(in + REC, 1);
    make_record(in + 2 * REC, 2);
    assert(lwrb_init(&rb, mem, sizeof(mem)));
    res = lwrb_overwrite_records(&rb, in, REC, 3);
    assert(res.success == 1);
    assert(res.written_records == 2);
    assert(res.evicted_records == 0);
    assert(res.truncated_records == 1);
    assert(lwrb_get_full(&rb) == 2 * REC);
    assert(peeked_equals(&rb, in + REC, 2 * REC));
}

static void
test_capacity_and_wrap(void) {
    lwrb_record_overwrite_t res;
    uint8_t mem[9], a[REC], b[REC], c[REC], d[REC], e[REC], expect[2 * REC];
    lwrb_t rb;

    make_record(a, 1);
    make_record(b, 2);
    make_record(c, 3);
    make_record(d, 4);
    make_record(e, 5);
    assert(lwrb_init(&rb, mem, sizeof(mem))); /* 8 usable bytes, exactly 2 records */

    res = lwrb_overwrite_records(&rb, a, REC, 1);
    assert(res.success == 1 && res.written_records == 1 && res.evicted_records == 0);
    res = lwrb_overwrite_records(&rb, b, REC, 1);
    assert(res.success == 1 && res.written_records == 1 && res.evicted_records == 0);
    memcpy(expect, a, REC);
    memcpy(expect + REC, b, REC);
    assert(peeked_equals(&rb, expect, sizeof(expect)));

    /* Third record evicts the oldest; physical indices wrap. */
    res = lwrb_overwrite_records(&rb, c, REC, 1);
    assert(res.success == 1 && res.written_records == 1 && res.evicted_records == 1);
    memcpy(expect, b, REC);
    memcpy(expect + REC, c, REC);
    assert(peeked_equals(&rb, expect, sizeof(expect)));
    assert(lwrb_get_full(&rb) == 2 * REC);

    /* Wrapped, non-record-aligned indices are still a valid ring. */
    res = lwrb_overwrite_records(&rb, d, REC, 1);
    assert(res.success == 1 && res.evicted_records == 1);
    res = lwrb_overwrite_records(&rb, e, REC, 1);
    assert(res.success == 1 && res.evicted_records == 1);
    memcpy(expect, d, REC);
    memcpy(expect + REC, e, REC);
    assert(peeked_equals(&rb, expect, sizeof(expect)));
}

static void
test_oversized(void) {
    uint8_t mem[9], in[3 * REC], old[2 * REC], expect[2 * REC];
    lwrb_t rb;
    lwrb_record_overwrite_t res;

    make_record(in, 10);
    make_record(in + REC, 11);
    make_record(in + 2 * REC, 12);
    assert(lwrb_init(&rb, mem, sizeof(mem)));

    /* Empty ring: prefix truncation only. */
    res = lwrb_overwrite_records(&rb, in, REC, 3);
    assert(res.success == 1 && res.written_records == 2);
    assert(res.evicted_records == 0 && res.truncated_records == 1);
    memcpy(expect, in + REC, 2 * REC);
    assert(peeked_equals(&rb, expect, sizeof(expect)));

    /* Occupied ring: the displaced old records are counted separately. */
    make_record(old, 20);
    make_record(old + REC, 21);
    assert(lwrb_overwrite_records(&rb, old, REC, 2).success == 1);
    res = lwrb_overwrite_records(&rb, in, REC, 3);
    assert(res.success == 1 && res.written_records == 2);
    assert(res.evicted_records == 2 && res.truncated_records == 1);
    assert(peeked_equals(&rb, expect, sizeof(expect)));
}

static void
test_nondivisible_backing(void) {
    uint8_t mem[10], a[REC], b[REC], c[REC], expect[2 * REC];
    lwrb_t rb;
    lwrb_record_overwrite_t res;

    make_record(a, 1);
    make_record(b, 2);
    make_record(c, 3);
    assert(lwrb_init(&rb, mem, sizeof(mem))); /* 9 usable bytes -> floor(9/4) = 2 records */

    res = lwrb_overwrite_records(&rb, a, REC, 1);
    assert(res.success == 1 && res.evicted_records == 0);
    res = lwrb_overwrite_records(&rb, b, REC, 1);
    assert(res.success == 1 && res.evicted_records == 0);
    assert(lwrb_get_full(&rb) == 2 * REC);
    res = lwrb_overwrite_records(&rb, c, REC, 1);
    assert(res.success == 1 && res.evicted_records == 1 && res.truncated_records == 0);
    memcpy(expect, b, REC);
    memcpy(expect + REC, c, REC);
    assert(peeked_equals(&rb, expect, sizeof(expect)));
}

static void
test_invalid_inputs(void) {
    uint8_t mem[9], in[REC], junk[3], before[REC];
    lwrb_t rb;
    lwrb_record_overwrite_t res;

    make_record(in, 1);
    memset(junk, 0xEE, sizeof(junk));
    assert(lwrb_init(&rb, mem, sizeof(mem)));
    assert(lwrb_overwrite_records(&rb, in, REC, 1).success == 1);

    assert(lwrb_overwrite_records(NULL, in, REC, 1).success == 0);
    assert(lwrb_overwrite_records(&rb, NULL, REC, 1).success == 0);
    assert(lwrb_overwrite_records(&rb, in, 0, 1).success == 0);
    assert(lwrb_overwrite_records(&rb, in, REC, 0).success == 0);
    assert(lwrb_overwrite_records(&rb, in, 3, 1).success == 0); /* stored 4 bytes are not 3-byte records */

    /* Occupancy not divisible by the record size: reject without mutation. */
    assert(lwrb_write(&rb, junk, sizeof(junk)) == sizeof(junk)); /* 4 + 3 bytes stored */
    assert(lwrb_get_full(&rb) == REC + sizeof(junk));
    assert(lwrb_peek(&rb, 0, before, REC) == REC);
    res = lwrb_overwrite_records(&rb, in, REC, 1);
    assert(res.success == 0 && res.written_records == 0);
    assert(lwrb_get_full(&rb) == REC + sizeof(junk));
    assert(lwrb_peek(&rb, 0, before, REC) == REC);

    /* Corrupted index metadata: reject before any write. */
    force_w_ptr(&rb, (lwrb_sz_t)99);
    res = lwrb_overwrite_records(&rb, in, REC, 1);
    assert(res.success == 0);

    /* Capacity smaller than one record. */
    {
        uint8_t tiny[1];
        lwrb_t rt;
        assert(lwrb_init(&rt, tiny, sizeof(tiny)));
        assert(lwrb_overwrite_records(&rt, in, REC, 1).success == 0);
    }

    /* Count-to-byte multiplication overflow. */
    {
        lwrb_sz_t huge = (lwrb_sz_t)-1 / REC + 1;
        assert(lwrb_overwrite_records(&rb, in, REC, huge).success == 0);
    }

    /* Aliasing: input inside the backing store, inside the context, or a
     * backing store overlapping the context. */
    assert(lwrb_init(&rb, mem, sizeof(mem)));
    assert(lwrb_overwrite_records(&rb, mem + 1, REC, 1).success == 0);
    assert(lwrb_overwrite_records(&rb, &rb, REC, 1).success == 0);
    {
        lwrb_t alias;
        memset(&alias, 0, sizeof(alias));
        assert(lwrb_init(&alias, &alias, sizeof(alias)));
        assert(lwrb_overwrite_records(&alias, in, REC, 1).success == 0);
    }
}

static void
test_reference_model(void) {
    enum { CAP = 6, OPS = 10000 };
    uint8_t mem[CAP * REC + 1];
    uint8_t model[CAP * REC];
    uint8_t in[(CAP + 3) * REC];
    uint32_t model_count = 0;
    uint32_t seed = 0x12345678u;
    uint32_t next_id = 1;
    lwrb_t rb;
    int op;

    assert(lwrb_init(&rb, mem, sizeof(mem)));
    for (op = 0; op < OPS; ++op) {
        lwrb_record_overwrite_t res;
        uint32_t n, kept, dropped, evicted, k;

        seed = seed * 1103515245u + 12345u;
        n = 1u + (seed >> 16) % (CAP + 3);
        for (k = 0; k < n; ++k) {
            make_id_record(in + k * REC, next_id + k);
        }
        res = lwrb_overwrite_records(&rb, in, REC, n);

        kept = n > (uint32_t)CAP ? (uint32_t)CAP : n;
        dropped = n - kept;
        evicted = model_count + kept > (uint32_t)CAP ? model_count + kept - (uint32_t)CAP : 0;
        assert(res.success == 1);
        assert(res.written_records == kept);
        assert(res.truncated_records == dropped);
        assert(res.evicted_records == evicted);
        assert(evicted <= model_count);

        memmove(model, model + evicted * REC, (model_count - evicted) * REC);
        model_count -= evicted;
        memcpy(model + model_count * REC, in + dropped * REC, kept * REC);
        model_count += kept;
        next_id += n;

        assert(lwrb_get_full(&rb) == model_count * REC);
        assert(peeked_equals(&rb, model, model_count * REC));
    }
}

#if defined(LWRB_DEV)
struct evt {
    lwrb_evt_type_t type;
    lwrb_sz_t bp;
};

static struct evt evts[8];
static unsigned evt_count;

static void
on_evt(lwrb_t* buff, lwrb_evt_type_t type, lwrb_sz_t bp) {
    (void)buff;
    if (evt_count < sizeof(evts) / sizeof(evts[0])) {
        evts[evt_count].type = type;
        evts[evt_count].bp = bp;
        ++evt_count;
    }
}

static void
test_legacy_bytes(void) {
    uint8_t mem[10], in[12], out[9];
    lwrb_t rb;

    memset(in, 0x5A, sizeof(in));
    assert(lwrb_init(&rb, mem, sizeof(mem)));
    lwrb_set_evt_fn(&rb, on_evt);
    evt_count = 0;

    /* Oversized: reset, then write capacity-minus-one bytes; return input length. */
    assert(lwrb_overwrite(&rb, in, sizeof(in)) == sizeof(in));
    assert(lwrb_get_full(&rb) == sizeof(mem) - 1);
    assert(evt_count == 2);
    assert(evts[0].type == LWRB_EVT_RESET);
    assert(evts[1].type == LWRB_EVT_WRITE && evts[1].bp == sizeof(mem) - 1);
    assert(lwrb_peek(&rb, 0, out, sizeof(out)) == sizeof(out));
    for (unsigned i = 0; i < sizeof(out); ++i) {
        assert(out[i] == 0x5A);
    }

    /* Partial eviction: READ(deficit) then WRITE(input). */
    assert(lwrb_init(&rb, mem, sizeof(mem)));
    lwrb_set_evt_fn(&rb, on_evt);
    evt_count = 0;
    assert(lwrb_overwrite(&rb, in, 7) == 7);
    assert(evt_count == 1 && evts[0].type == LWRB_EVT_WRITE && evts[0].bp == 7);
    evt_count = 0;
    assert(lwrb_overwrite(&rb, in, 5) == 5);
    assert(evt_count == 2);
    assert(evts[0].type == LWRB_EVT_READ && evts[0].bp == 3);
    assert(evts[1].type == LWRB_EVT_WRITE && evts[1].bp == 5);
    assert(lwrb_get_full(&rb) == sizeof(mem) - 1);

    /* Invalid inputs keep the original zero return. */
    assert(lwrb_overwrite(&rb, NULL, 3) == 0);
    assert(lwrb_overwrite(NULL, in, 3) == 0);
    assert(lwrb_overwrite(&rb, in, 0) == 0);

    lwrb_reset(&rb);
    assert(lwrb_get_full(&rb) == 0);
}
#endif /* LWRB_DEV */

int
main(void) {
    test_fixture();
    test_capacity_and_wrap();
    test_oversized();
    test_nondivisible_backing();
    test_invalid_inputs();
    test_reference_model();
#if defined(LWRB_DEV)
    test_legacy_bytes();
#endif
    printf("record overwrite tests passed\n");
    return 0;
}

#endif /* BB_TEST_ORIGINAL */
