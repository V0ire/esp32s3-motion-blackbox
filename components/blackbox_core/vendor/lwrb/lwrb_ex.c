/**
 * \file            lwrb_ex.c
 * \brief           Lightweight ring buffer - extended functions
 *
 * Modified for the Embedded Event Black Box course project (2026-11-16):
 * the byte overwrite and the new fixed-record overwrite share one internal
 * eviction/truncation implementation. See components/blackbox_core/UPSTREAM.md.
 */

/*
 * Copyright (c) 2024 Tilen MAJERLE
 *
 * Permission is hereby granted, free of charge, to any person
 * obtaining a copy of this software and associated documentation
 * files (the "Software"), to deal in the Software without restriction,
 * including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES
 * OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE
 * AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
 * HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 *
 * This file is part of LwRB - Lightweight ring buffer library.
 *
 * Author:          Tilen MAJERLE <tilen@majerle.eu>
 * Version:         v3.3.0
 */
#include "lwrb/lwrb.h"

#include <stdint.h>

#define BUF_IS_VALID(b) ((b) != NULL && (b)->buff != NULL && (b)->size > 0)
#define BUF_MIN(x, y)   ((x) < (y) ? (x) : (y))

#ifdef LWRB_DISABLE_ATOMIC
#define LWRB_EX_LOAD(var) (var)
#else
#define LWRB_EX_LOAD(var) atomic_load_explicit(&(var), memory_order_relaxed)
#endif

/**
 * \brief           Shared overwrite core for byte and fixed-record retention.
 * \note            Retains only the newest whole units. Old units displaced by
 *                  the incoming data and units dropped from an oversized input
 *                  are reported separately; the legacy byte caller ignores both.
 * \return          Number of whole units written
 */
static lwrb_sz_t
lwrb_overwrite_units(lwrb_t* buff, const void* data, lwrb_sz_t units, lwrb_sz_t unit, lwrb_sz_t* evicted,
                     lwrb_sz_t* truncated) {
    const uint8_t* d = data;
    lwrb_sz_t cap_units, occ_units, free_units, written;

    *evicted = 0;
    *truncated = 0;
    cap_units = (buff->size - 1) / unit;
    occ_units = lwrb_get_full(buff) / unit;
    if (units > cap_units) {
        /*
         * Oversized input: drop the oldest part of the input instead of
         * letting the byte suffix decide record boundaries.
         */
        *evicted = occ_units;
        *truncated = units - cap_units;
        d += (units - cap_units) * unit;
        units = cap_units;
        lwrb_reset(buff);
        written = lwrb_write(buff, d, units * unit);
        return written / unit;
    }
    free_units = cap_units - occ_units;
    if (units > free_units) {
        /* Discard exactly the oldest whole units that make room. */
        *evicted = units - free_units;
        lwrb_skip(buff, *evicted * unit);
    }
    written = lwrb_write(buff, d, units * unit);
    return written / unit;
}

/**
 * \brief           Overwrite a ring buffer that holds fixed-size records.
 * \param[in]       buff: Buffer handle
 * \param[in]       data: Input records; readable for record_count * record_size bytes
 * \param[in]       record_size: Size of one record in bytes
 * \param[in]       record_count: Number of input records
 * \return          Result with written/evicted/truncated record counts.
 *                  \ref lwrb_record_overwrite_t.success is 0 when the inputs were
 *                  rejected; rejected calls never modify buffer bytes or indices.
 * \note            Retains only complete newest records. Physical read/write
 *                  indices need not be record-aligned; the stored byte count must be.
 * \note            Single-owner operation. Upstream atomics do not make concurrent
 *                  overwrite safe.
 */
lwrb_record_overwrite_t
lwrb_overwrite_records(lwrb_t* buff, const void* data, lwrb_sz_t record_size, lwrb_sz_t record_count) {
    lwrb_record_overwrite_t res = {0, 0, 0, 0};
    lwrb_sz_t bytes, cap_bytes, cap_units, full, written, evicted, truncated;
    uintptr_t data_addr, ring_addr, ctx_addr;
    lwrb_sz_t r_ptr, w_ptr;

    if (!BUF_IS_VALID(buff) || data == NULL || record_size == 0 || record_count == 0) {
        return res;
    }
    if (record_count > (lwrb_sz_t)-1 / record_size) {
        return res;
    }
    bytes = record_count * record_size;
    cap_bytes = buff->size - 1;
    cap_units = cap_bytes / record_size;
    if (cap_units == 0) {
        return res;
    }
    full = lwrb_get_full(buff);
    if (full > cap_bytes || full % record_size != 0) {
        return res;
    }
    r_ptr = LWRB_EX_LOAD(buff->r_ptr);
    w_ptr = LWRB_EX_LOAD(buff->w_ptr);
    if (r_ptr >= buff->size || w_ptr >= buff->size) {
        return res;
    }

    /* Address-span checks avoid overflow and unrelated-pointer subtraction. */
    data_addr = (uintptr_t)data;
    ring_addr = (uintptr_t)buff->buff;
    ctx_addr = (uintptr_t)buff;
    if (data_addr > UINTPTR_MAX - (uintptr_t)bytes) {
        return res;
    }
    if ((uintptr_t)buff->size > UINTPTR_MAX - ring_addr || sizeof(*buff) > UINTPTR_MAX - ctx_addr) {
        return res;
    }
    if (data_addr < ring_addr + (uintptr_t)buff->size && ring_addr < data_addr + (uintptr_t)bytes) {
        return res;
    }
    if (data_addr < ctx_addr + (uintptr_t)sizeof(*buff) && ctx_addr < data_addr + (uintptr_t)bytes) {
        return res;
    }
    if (ring_addr < ctx_addr + (uintptr_t)sizeof(*buff) && ctx_addr < ring_addr + (uintptr_t)buff->size) {
        return res;
    }

    written = lwrb_overwrite_units(buff, data, record_count, record_size, &evicted, &truncated);
    res.written_records = written;
    res.evicted_records = evicted;
    res.truncated_records = truncated;
    res.success = (written == (record_count > cap_units ? cap_units : record_count));
    return res;
}

#if defined(LWRB_DEV)

/* Do not build if development mode isn't enabled */

/**
 * \brief           Writes data to buffer with overwrite function, if no enough space to hold
 *                  complete input data object.
 * \note            Similar to \ref lwrb_write but overwrites
 * \param[in]       buff: Buffer handle
 * \param[in]       data: Data to write to ring buffer
 * \param[in]       btw: Bytes To Write, length
 * \return          Number of bytes written to buffer, will always return btw
 * \note            Functionality is primary two parts, always writes some linear region, then
 *                      writes the wrap region if there is more data to write. The r indicator is advanced if w overtakes
 *                      it. This operation is a read op as well as a write op. For thread-safety mutexes may be desired,
 *                      see documentation.
 */
lwrb_sz_t
lwrb_overwrite(lwrb_t* buff, const void* data, lwrb_sz_t btw) {
    lwrb_sz_t evicted, truncated;

    if (!BUF_IS_VALID(buff) || data == NULL || btw == 0) {
        return 0;
    }
    (void)lwrb_overwrite_units(buff, data, btw, 1, &evicted, &truncated);
    return btw;
}

/**
 * \brief           Move one ring buffer to another, up to the amount of data in the source, or amount 
 *                      of data free in the destination.
 * \param[in]       dest: Buffer handle that the copied data will be written to
 * \param[in]       src:  Buffer handle that the copied data will come from.
 *                      Source buffer will be effectively read upon operation.
 * \return          Number of bytes written to destination buffer
 * \note            This operation is a read op to the source, on success it will update the r index. 
 *                  As well as a write op to the destination, and may update the w index.
 *                  For thread-safety mutexes may be desired, see documentation.
 */
lwrb_sz_t
lwrb_move(lwrb_t* dest, lwrb_t* src) {
    lwrb_sz_t len_to_copy, len_to_copy_orig, src_full, dest_free;

    if (!BUF_IS_VALID(dest) || !BUF_IS_VALID(src)) {
        return 0;
    }
    src_full = lwrb_get_full(src);
    dest_free = lwrb_get_free(dest);
    len_to_copy = BUF_MIN(src_full, dest_free);
    len_to_copy_orig = len_to_copy;

    /* Calculations for available length to copy is done above.
        We safely assume operations inside loop will properly complete. */
    while (len_to_copy > 0) {
        lwrb_sz_t max_seq_read, max_seq_write, op_len;
        const uint8_t* d_src;
        uint8_t* d_dst;

        /* Calculate data */
        max_seq_read = lwrb_get_linear_block_read_length(src);
        max_seq_write = lwrb_get_linear_block_write_length(dest);
        op_len = BUF_MIN(max_seq_read, max_seq_write);
        op_len = BUF_MIN(len_to_copy, op_len);

        /* Get addresses */
        d_src = lwrb_get_linear_block_read_address(src);
        d_dst = lwrb_get_linear_block_write_address(dest);

        /* Byte by byte copy */
        for (lwrb_sz_t i = 0; i < op_len; ++i) {
            *d_dst++ = *d_src++;
        }

        lwrb_advance(dest, op_len);
        lwrb_skip(src, op_len);
        len_to_copy -= op_len;
        if (op_len == 0) {
            /* Hard error... */
            return 0;
        }
    }
    return len_to_copy_orig;
}

#endif /* defined(LWRB_DEV) */
