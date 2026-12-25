/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure-C capture stream validation, ring zeroing, drift resync, and peak telemetry
 * for Xiaomi 13 (fuxi) AudioProbe.cpp. Host-tested under ASan+UBSan by
 * package/tests/fuxi_audio_capture_host.c.
 *
 * Single audio-thread ownership:
 *  - Capture tokens come from the monotonic GPR token allocator (never 0, never reset).
 *  - stopInput() / startInput() retire all active slots and bump generation so late
 *    AR_OP_READ_DONE packets from a prior session cannot corrupt capInFlight/capPos/mic_ring.
 *  - capPos stays anchored to NativeIOA2Audio mic_anchor_host with bounded drift resync. */
#ifndef FUXI_AUDIO_CAPTURE_H
#define FUXI_AUDIO_CAPTURE_H

#include <stddef.h>
#include <stdint.h>
#include "ShengAudioReach.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FUXI_CAP_SLOTS 8u
#define FUXI_CAP_PERIOD_FRAMES 480u                               /* 10 ms @ 48 kHz */
#define FUXI_CAP_IN_LATENCY_FRAMES (2u * FUXI_CAP_PERIOD_FRAMES)  /* 960 = 20 ms */
#define FUXI_CAP_IN_SAFETY_FRAMES  (4u * FUXI_CAP_PERIOD_FRAMES)  /* 1920 = 40 ms */
#define FUXI_CAP_DRIFT_MAX_FRAMES  (4u * FUXI_CAP_PERIOD_FRAMES)  /* 1920 = 40 ms */

typedef struct {
    uint32_t token;
    uint32_t gen;
    uint32_t active;
} FuxiCapSlot;

typedef struct {
    uint64_t base;
    uint32_t slot_bytes;
    uint32_t slots;
    uint32_t handle;
    uint32_t endpoint;
    uint32_t generation;
    uint32_t active;
    uint32_t pending;
    uint32_t cursor;
    uint32_t rejected;
    FuxiCapSlot slot[FUXI_CAP_SLOTS];
} FuxiCapStream;

static inline void fuxi_cap_retire(FuxiCapStream *s)
{
    if (!s) return;
    s->active = 0u;
    s->pending = 0u;
    for (uint32_t i = 0u; i < FUXI_CAP_SLOTS; ++i) {
        s->slot[i].token = 0u;
        s->slot[i].gen = 0u;
        s->slot[i].active = 0u;
    }
    if (++s->generation == 0u) s->generation = 1u;
}

static inline int fuxi_cap_begin(FuxiCapStream *s, uint64_t base, uint32_t slot_bytes,
                                 uint32_t slots, uint32_t handle, uint32_t endpoint)
{
    if (!s || !base || !slot_bytes || !slots || slots > FUXI_CAP_SLOTS ||
        !handle || !endpoint || base > UINT64_MAX - (uint64_t)slot_bytes * slots) {
        return 0;
    }
    fuxi_cap_retire(s);
    s->base = base;
    s->slot_bytes = slot_bytes;
    s->slots = slots;
    s->handle = handle;
    s->endpoint = endpoint;
    s->cursor = 0u;
    s->active = 1u;
    return 1;
}

/* Reserve a free slot for an outgoing AR_OP_READ before sending. */
static inline int fuxi_cap_reserve(FuxiCapStream *s, uint32_t token, uint32_t *out_slot)
{
    if (!s || !s->active || !token || !out_slot) return 0;
    for (uint32_t i = 0u; i < s->slots; ++i) {
        if (s->slot[i].active && s->slot[i].token == token) return 0;
    }
    for (uint32_t n = 0u; n < s->slots; ++n) {
        const uint32_t i = (s->cursor + n) % s->slots;
        if (!s->slot[i].active) {
            s->slot[i].token = token;
            s->slot[i].gen = s->generation;
            s->slot[i].active = 1u;
            s->pending++;
            s->cursor = (i + 1u) % s->slots;
            *out_slot = i;
            return 1;
        }
    }
    return 0;
}

static inline void fuxi_cap_cancel(FuxiCapStream *s, uint32_t slot)
{
    if (!s || slot >= s->slots || !s->slot[slot].active) return;
    s->slot[slot].token = 0u;
    s->slot[slot].gen = 0u;
    s->slot[slot].active = 0u;
    if (s->pending) s->pending--;
}

/* Validate an incoming AR_OP_READ_DONE completion against the active capture stream.
 * Returns:
 *   1  valid completion (slot consumed, *out_slot set, offset/data_bytes verified)
 *  -1  identified DSP error (a->status != 0, slot consumed, *out_slot set)
 *   0  stale, untrusted, or malformed completion (ignored; slot kept if bounds malformed) */
static inline int fuxi_cap_complete(FuxiCapStream *s, const ArAnswer *a, uint32_t *out_slot)
{
    if (!s || !a || !out_slot || !s->active ||
        a->opcode != AR_OP_READ_DONE ||
        a->src_port != s->endpoint ||
        a->handle != s->handle ||
        a->address < s->base ||
        (a->address - s->base) >= (uint64_t)s->slot_bytes * s->slots ||
        ((a->address - s->base) % s->slot_bytes) != 0u) {
        if (s) s->rejected++;
        return 0;
    }
    const uint32_t slot = (uint32_t)((a->address - s->base) / s->slot_bytes);
    if (!a->token || !s->slot[slot].active ||
        s->slot[slot].token != a->token ||
        s->slot[slot].gen != s->generation) {
        s->rejected++;
        return 0;
    }
    if (!a->status &&
        ((a->offset & 1u) || (a->data_bytes & 1u) ||
         a->offset > s->slot_bytes || a->data_bytes > s->slot_bytes - a->offset)) {
        s->rejected++;
        return 0;
    }
    fuxi_cap_cancel(s, slot);
    *out_slot = slot;
    return a->status ? -1 : 1;
}

/* Zero `count` interleaved frames of `channels` samples in `ring` starting at frame `start`. */
static inline void fuxi_cap_ring_zero(int16_t *ring, uint32_t ring_frames, uint32_t channels,
                                      uint64_t start, uint64_t count)
{
    if (!ring || !ring_frames || !channels || !count) return;
    if (count >= ring_frames) {
        const size_t samples = (size_t)ring_frames * channels;
        for (size_t i = 0u; i < samples; ++i) ring[i] = 0;
        return;
    }
    uint32_t idx = (uint32_t)(start % ring_frames);
    for (uint64_t n = 0u; n < count; ++n) {
        int16_t *frame = ring + (size_t)idx * channels;
        for (uint32_t c = 0u; c < channels; ++c) frame[c] = 0;
        if (++idx == ring_frames) idx = 0u;
    }
}

/* Write `take` mono samples as interleaved `channels` frames starting at `start`,
 * duplicating each mono sample across every channel. */
static inline void fuxi_cap_write_mono_frames(int16_t *ring, uint32_t ring_frames,
                                              uint32_t channels, uint64_t start,
                                              const int16_t *mono, uint32_t take)
{
    if (!ring || !ring_frames || !channels || !mono || !take) return;
    uint32_t idx = (uint32_t)(start % ring_frames);
    for (uint32_t i = 0u; i < take; ++i) {
        int16_t *frame = ring + (size_t)idx * channels;
        const int16_t sample = mono[i];
        for (uint32_t c = 0u; c < channels; ++c) frame[c] = sample;
        if (++idx == ring_frames) idx = 0u;
    }
}

/* Bounded drift resync for interleaved capture write cursor against host-anchored `elapsed`.
 * Leaves `cap_pos` untouched when |elapsed - cap_pos| <= max_drift.
 * When exceeded, snaps `cap_pos` to `elapsed - take` (clamped at 0) and zeros
 * the skipped gap (or stale ahead range) in `ring` so CoreAudio never reads stale audio. */
static inline uint64_t fuxi_cap_resync(int16_t *ring, uint32_t ring_frames, uint32_t channels,
                                       uint64_t cap_pos, uint64_t elapsed,
                                       uint32_t take, uint32_t max_drift,
                                       int *did_resync)
{
    if (!ring || !ring_frames || !channels) {
        if (did_resync) *did_resync = 0;
        return cap_pos;
    }
    const uint64_t drift = (elapsed >= cap_pos) ? (elapsed - cap_pos) : (cap_pos - elapsed);
    if (drift <= max_drift) {
        if (did_resync) *did_resync = 0;
        return cap_pos;
    }
    const uint64_t target = (elapsed > take) ? (elapsed - take) : 0u;
    if (target > cap_pos) {
        fuxi_cap_ring_zero(ring, ring_frames, channels, cap_pos, target - cap_pos);
    } else if (cap_pos > target) {
        fuxi_cap_ring_zero(ring, ring_frames, channels, target, cap_pos - target);
    }
    if (did_resync) *did_resync = 1;
    return target;
}

/* Compute per-period peak absolute int16 sample clamped to 0x7fff without signed overflow. */
static inline int32_t fuxi_cap_peak_i16(const int16_t *samples, uint32_t count)
{
    if (!samples || !count) return 0;
    int32_t peak = 0;
    for (uint32_t i = 0u; i < count; ++i) {
        const int32_t s = (int32_t)samples[i];
        const int32_t a = s < 0 ? -s : s;
        if (a > peak) peak = a;
    }
    return peak > 0x7fff ? 0x7fff : peak;
}

#ifdef __cplusplus
}
#endif

#endif /* FUXI_AUDIO_CAPTURE_H */
