/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan+UBSan unit test for package/FuxiAudioCapture.h */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "FuxiAudioCapture.h"
#include "ShengGpr.h"

#define BASE_ADDR 0x1d0008000ULL
#define SLOT_BYTES (FUXI_CAP_PERIOD_FRAMES * 2u)
#define MAP_HANDLE 0x12345u
#define RING_FRAMES 8192u

static ArAnswer make_read_done(uint32_t token, uint32_t slot, uint32_t handle,
                               uint32_t status, uint32_t offset, uint32_t bytes)
{
    ArAnswer a;
    memset(&a, 0, sizeof a);
    a.opcode = AR_OP_READ_DONE;
    a.src_port = AR_IID_CAP_SHMEM;
    a.token = token;
    a.handle = handle;
    a.status = status;
    a.address = BASE_ADDR + (uint64_t)slot * SLOT_BYTES;
    a.offset = offset;
    a.data_bytes = bytes;
    return a;
}

static void test_constants(void)
{
    assert(FUXI_CAP_IN_LATENCY_FRAMES == 960u);
    assert(FUXI_CAP_IN_SAFETY_FRAMES == 1920u);
    assert(FUXI_CAP_IN_LATENCY_FRAMES + FUXI_CAP_IN_SAFETY_FRAMES == 2880u);
    assert(FUXI_CAP_DRIFT_MAX_FRAMES == 1920u);
}

static void test_token_and_slot_validation(void)
{
    FuxiCapStream s;
    memset(&s, 0, sizeof s);

    /* Invalid begin arguments rejected. */
    assert(fuxi_cap_begin(&s, 0, SLOT_BYTES, FUXI_CAP_SLOTS, MAP_HANDLE, AR_IID_CAP_SHMEM) == 0);
    assert(fuxi_cap_begin(&s, BASE_ADDR, SLOT_BYTES, FUXI_CAP_SLOTS + 1u, MAP_HANDLE, AR_IID_CAP_SHMEM) == 0);
    assert(fuxi_cap_begin(&s, UINT64_MAX - 100u, SLOT_BYTES, FUXI_CAP_SLOTS, MAP_HANDLE, AR_IID_CAP_SHMEM) == 0);
    assert(fuxi_cap_begin(&s, BASE_ADDR, SLOT_BYTES, FUXI_CAP_SLOTS, 0, AR_IID_CAP_SHMEM) == 0);

    /* Start session 1. */
    assert(fuxi_cap_begin(&s, BASE_ADDR, SLOT_BYTES, FUXI_CAP_SLOTS, MAP_HANDLE, AR_IID_CAP_SHMEM) == 1);
    assert(s.generation == 1u);
    assert(s.active == 1u);
    assert(s.pending == 0u);

    /* Token 0 must be refused. */
    uint32_t slot = 99u;
    assert(fuxi_cap_reserve(&s, 0, &slot) == 0);

    /* Reserve two slots with monotonic tokens. */
    uint32_t slot0 = 99u, slot1 = 99u;
    assert(fuxi_cap_reserve(&s, 101u, &slot0) == 1);
    assert(fuxi_cap_reserve(&s, 102u, &slot1) == 1);
    assert(slot0 == 0u && slot1 == 1u);
    assert(s.pending == 2u);

    /* Duplicate active token rejected. */
    assert(fuxi_cap_reserve(&s, 101u, &slot) == 0);

    /* Reject wrong handle, wrong port, unaligned/oob address, wrong token. */
    ArAnswer bad = make_read_done(101u, slot0, MAP_HANDLE + 1u, 0, 0, SLOT_BYTES);
    assert(fuxi_cap_complete(&s, &bad, &slot) == 0);

    bad = make_read_done(101u, slot0, MAP_HANDLE, 0, 0, SLOT_BYTES);
    bad.src_port = AR_IID_PLAY_SHMEM;
    assert(fuxi_cap_complete(&s, &bad, &slot) == 0);

    bad = make_read_done(101u, slot0, MAP_HANDLE, 0, 0, SLOT_BYTES);
    bad.address = BASE_ADDR - SLOT_BYTES;
    assert(fuxi_cap_complete(&s, &bad, &slot) == 0);

    bad = make_read_done(101u, slot0, MAP_HANDLE, 0, 0, SLOT_BYTES);
    bad.address = BASE_ADDR + (uint64_t)FUXI_CAP_SLOTS * SLOT_BYTES;
    assert(fuxi_cap_complete(&s, &bad, &slot) == 0);

    bad = make_read_done(101u, slot0, MAP_HANDLE, 0, 0, SLOT_BYTES);
    bad.address = BASE_ADDR + 128u;
    assert(fuxi_cap_complete(&s, &bad, &slot) == 0);

    bad = make_read_done(999u, slot0, MAP_HANDLE, 0, 0, SLOT_BYTES);
    assert(fuxi_cap_complete(&s, &bad, &slot) == 0);

    /* Reject malformed offset / data_bytes / odd alignment without consuming slot. */
    bad = make_read_done(101u, slot0, MAP_HANDLE, 0, 1u, 10u);
    assert(fuxi_cap_complete(&s, &bad, &slot) == 0);
    bad = make_read_done(101u, slot0, MAP_HANDLE, 0, 0, SLOT_BYTES + 2u);
    assert(fuxi_cap_complete(&s, &bad, &slot) == 0);
    bad = make_read_done(101u, slot0, MAP_HANDLE, 0, 16u, SLOT_BYTES);
    assert(fuxi_cap_complete(&s, &bad, &slot) == 0);
    bad = make_read_done(101u, slot0, MAP_HANDLE, 0, 0, 11u);
    assert(fuxi_cap_complete(&s, &bad, &slot) == 0);
    assert(s.pending == 2u);

    /* Valid completion consumes slot 0. */
    ArAnswer ok = make_read_done(101u, slot0, MAP_HANDLE, 0, 4u, SLOT_BYTES - 4u);
    assert(fuxi_cap_complete(&s, &ok, &slot) == 1);
    assert(slot == slot0 && s.pending == 1u);

    /* Replay of already-consumed slot 0 is rejected. */
    assert(fuxi_cap_complete(&s, &ok, &slot) == 0);

    /* Non-zero status returns -1 and consumes slot 1. */
    ArAnswer err = make_read_done(102u, slot1, MAP_HANDLE, 5u, 0, 0);
    assert(fuxi_cap_complete(&s, &err, &slot) == -1);
    assert(slot == slot1 && s.pending == 0u);

    /* Retire + restart session 2: late completion from session 1 must be rejected
     * even when slot 0 is re-armed with a new token. */
    assert(fuxi_cap_reserve(&s, 103u, &slot0) == 1);
    fuxi_cap_retire(&s);
    assert(s.active == 0u && s.pending == 0u && s.generation == 2u);
    ArAnswer late = make_read_done(103u, slot0, MAP_HANDLE, 0, 0, SLOT_BYTES);
    assert(fuxi_cap_complete(&s, &late, &slot) == 0);

    assert(fuxi_cap_begin(&s, BASE_ADDR, SLOT_BYTES, FUXI_CAP_SLOTS, MAP_HANDLE, AR_IID_CAP_SHMEM) == 1);
    assert(s.generation == 3u);
    assert(fuxi_cap_reserve(&s, 200u, &slot0) == 1);
    assert(fuxi_cap_complete(&s, &late, &slot) == 0);
    ArAnswer ok2 = make_read_done(200u, slot0, MAP_HANDLE, 0, 0, SLOT_BYTES);
    assert(fuxi_cap_complete(&s, &ok2, &slot) == 1);

    /* Cancel path frees slot on send failure. */
    assert(fuxi_cap_reserve(&s, 201u, &slot1) == 1);
    assert(s.pending == 1u);
    fuxi_cap_cancel(&s, slot1);
    assert(s.pending == 0u);
    assert(fuxi_cap_complete(&s, &ok2, &slot) == 0);

    /* Generation wrap skips 0. */
    s.generation = UINT32_MAX;
    fuxi_cap_retire(&s);
    assert(s.generation == 1u);
}

static void test_drift_resync_and_zeroing(void)
{
    int16_t ring[RING_FRAMES];
    for (uint32_t i = 0u; i < RING_FRAMES; ++i) ring[i] = 1234;

    /* Within threshold (== 1920): no resync, ring untouched. */
    int resync = 1;
    uint64_t pos = fuxi_cap_resync(ring, RING_FRAMES, 1u, 1000u, 2920u, 480u, FUXI_CAP_DRIFT_MAX_FRAMES, &resync);
    assert(resync == 0 && pos == 1000u);
    assert(ring[1000] == 1234);

    /* Behind by > 40 ms: snap forward to elapsed - take and zero skipped gap [1000, 4520). */
    pos = fuxi_cap_resync(ring, RING_FRAMES, 1u, 1000u, 5000u, 480u, FUXI_CAP_DRIFT_MAX_FRAMES, &resync);
    assert(resync == 1 && pos == 4520u);
    assert(ring[999] == 1234);
    for (uint32_t i = 1000u; i < 4520u; ++i) assert(ring[i] == 0);
    assert(ring[4520] == 1234);

    /* Wrap-around gap zeroing: [8000, 8400) wraps across RING_FRAMES=8192. */
    for (uint32_t i = 0u; i < RING_FRAMES; ++i) ring[i] = -777;
    pos = fuxi_cap_resync(ring, RING_FRAMES, 1u, 8000u, 10480u, 480u, FUXI_CAP_DRIFT_MAX_FRAMES, &resync);
    assert(resync == 1 && pos == 10000u);
    assert(ring[7999] == -777);
    for (uint32_t i = 8000u; i < RING_FRAMES; ++i) assert(ring[i] == 0);
    for (uint32_t i = 0u; i < (10000u % RING_FRAMES); ++i) assert(ring[i] == 0);
    assert(ring[10000u % RING_FRAMES] == -777);

    /* Ahead by > 40 ms: snap backward to elapsed - take and zero [520, 5000). */
    for (uint32_t i = 0u; i < RING_FRAMES; ++i) ring[i] = 555;
    pos = fuxi_cap_resync(ring, RING_FRAMES, 1u, 5000u, 1000u, 480u, FUXI_CAP_DRIFT_MAX_FRAMES, &resync);
    assert(resync == 1 && pos == 520u);
    assert(ring[519] == 555);
    for (uint32_t i = 520u; i < 5000u; ++i) assert(ring[i] == 0);
    assert(ring[5000] == 555);

    /* Huge stall > ring size zeros full ring safely. */
    for (uint32_t i = 0u; i < RING_FRAMES; ++i) ring[i] = 999;
    pos = fuxi_cap_resync(ring, RING_FRAMES, 1u, 0u, 30000u, 480u, FUXI_CAP_DRIFT_MAX_FRAMES, &resync);
    assert(resync == 1 && pos == 29520u);
    for (uint32_t i = 0u; i < RING_FRAMES; ++i) assert(ring[i] == 0);

    /* Elapsed < take clamps target to 0 cleanly without underflow. */
    for (uint32_t i = 0u; i < RING_FRAMES; ++i) ring[i] = 321;
    pos = fuxi_cap_resync(ring, RING_FRAMES, 1u, 5000u, 100u, 480u, FUXI_CAP_DRIFT_MAX_FRAMES, &resync);
    assert(resync == 1 && pos == 0u);
    for (uint32_t i = 0u; i < 5000u; ++i) assert(ring[i] == 0);
    assert(ring[5000] == 321);
}

static void test_multichannel_mic_ring(void)
{
    enum { CH = 4, FRAMES = RING_FRAMES };
    static int16_t ring[FRAMES * CH];

    /* Invalid channel count is a no-op. */
    for (uint32_t i = 0u; i < FRAMES * CH; ++i) ring[i] = 77;
    int resync = 1;
    uint64_t pos = fuxi_cap_resync(ring, FRAMES, 0u, 1000u, 5000u, 480u,
                                   FUXI_CAP_DRIFT_MAX_FRAMES, &resync);
    assert(resync == 0 && pos == 1000u && ring[0] == 77);

    /* Mono capture duplicated across all 4 interleaved channels, wrapping ring end. */
    const int16_t mono[4] = {1, -2, 3, -4};
    fuxi_cap_write_mono_frames(ring, FRAMES, CH, 8190u, mono, 4u);
    for (uint32_t f = 8190u; f < 8194u; ++f) {
        const uint32_t wrapped = f % FRAMES;
        for (uint32_t c = 0u; c < CH; ++c) {
            assert(ring[(size_t)wrapped * CH + c] == mono[f - 8190u]);
        }
    }
    assert(ring[(size_t)8189u * CH] == 77);
    assert(ring[(size_t)(8194u % FRAMES) * CH] == 77);

    /* Resync zeroes every interleaved channel of skipped frames only. */
    for (uint32_t i = 0u; i < FRAMES * CH; ++i) ring[i] = 123;
    pos = fuxi_cap_resync(ring, FRAMES, CH, 1000u, 5000u, 480u,
                          FUXI_CAP_DRIFT_MAX_FRAMES, &resync);
    assert(resync == 1 && pos == 4520u);
    assert(ring[(size_t)999u * CH] == 123);
    assert(ring[(size_t)4520u * CH] == 123);
    for (uint32_t f = 1000u; f < 4520u; ++f) {
        for (uint32_t c = 0u; c < CH; ++c) {
            assert(ring[(size_t)f * CH + c] == 0);
        }
    }

    /* Wrap-around gap zeroing across the interleaved ring boundary. */
    for (uint32_t i = 0u; i < FRAMES * CH; ++i) ring[i] = -5;
    pos = fuxi_cap_resync(ring, FRAMES, CH, 8000u, 10480u, 480u,
                          FUXI_CAP_DRIFT_MAX_FRAMES, &resync);
    assert(resync == 1 && pos == 10000u);
    assert(ring[(size_t)7999u * CH + 3u] == -5);
    assert(ring[(size_t)(10000u % FRAMES) * CH] == -5);
    for (uint32_t f = 8000u; f < FRAMES; ++f) {
        for (uint32_t c = 0u; c < CH; ++c) assert(ring[(size_t)f * CH + c] == 0);
    }
    for (uint32_t f = 0u; f < 10000u % FRAMES; ++f) {
        for (uint32_t c = 0u; c < CH; ++c) assert(ring[(size_t)f * CH + c] == 0);
    }

    /* Huge drift zeros the full interleaved ring safely. */
    for (uint32_t i = 0u; i < FRAMES * CH; ++i) ring[i] = 999;
    pos = fuxi_cap_resync(ring, FRAMES, CH, 0u, 30000u, 480u,
                          FUXI_CAP_DRIFT_MAX_FRAMES, &resync);
    assert(resync == 1 && pos == 29520u);
    for (uint32_t i = 0u; i < FRAMES * CH; ++i) assert(ring[i] == 0);
}

static void test_peak_i16(void)
{
    assert(fuxi_cap_peak_i16(NULL, 10u) == 0);
    const int16_t s0[] = {0, 0, 0};
    assert(fuxi_cap_peak_i16(s0, 0u) == 0);
    assert(fuxi_cap_peak_i16(s0, 3u) == 0);
    const int16_t s1[] = {-120, 450, -900, 300};
    assert(fuxi_cap_peak_i16(s1, 4u) == 900);
    const int16_t s2[] = {INT16_MIN, 123};
    assert(fuxi_cap_peak_i16(s2, 2u) == 0x7fff);
    const int16_t s3[] = {INT16_MAX, -1};
    assert(fuxi_cap_peak_i16(s3, 2u) == 0x7fff);
}

static void test_ar_parse_read_done_timestamp_not_offset(void)
{
    /* Regression test for fx_t22 silent mic: RD_SH_MEM_EP_DATA_BUFFER_DONE_V2 carries
     * timestamp_lsw/msw at payload +20/+24, NOT a byte offset into the capture buffer. */
    uint8_t payload[28];
    memset(payload, 0, sizeof payload);
    const uint64_t addr = BASE_ADDR + 2u * SLOT_BYTES;
    const uint32_t words[7] = {
        0u,                                 /* status = 0 */
        (uint32_t)(addr & 0xffffffffu),     /* buf_addr_lsw */
        (uint32_t)(addr >> 32),             /* buf_addr_msw */
        MAP_HANDLE,                         /* mem_map_handle */
        SLOT_BYTES,                         /* data_size = 960 */
        0x12345678u,                        /* timestamp_lsw (must NOT become a.offset!) */
        0x0000001bu,                        /* timestamp_msw */
    };
    for (unsigned i = 0; i < 7u; ++i) {
        payload[i * 4u + 0u] = (uint8_t)(words[i] & 0xffu);
        payload[i * 4u + 1u] = (uint8_t)((words[i] >> 8) & 0xffu);
        payload[i * 4u + 2u] = (uint8_t)((words[i] >> 16) & 0xffu);
        payload[i * 4u + 3u] = (uint8_t)((words[i] >> 24) & 0xffu);
    }
    uint8_t wire[128];
    GprPacket pkt;
    memset(&pkt, 0, sizeof pkt);
    pkt.src_domain = GPR_DOMAIN_ADSP;
    pkt.dst_domain = GPR_DOMAIN_APPS;
    pkt.src_port = AR_IID_CAP_SHMEM;
    pkt.dst_port = 0x2001u;
    pkt.token = 777u;
    pkt.opcode = AR_OP_READ_DONE;
    const uint32_t wire_len = gpr_encode(wire, sizeof wire, &pkt, payload, sizeof payload);
    assert(wire_len > 0u);

    ArAnswer a;
    memset(&a, 0, sizeof a);
    assert(ar_parse(wire, wire_len, &a) == ArReadDone);
    assert(a.offset == 0u);
    assert(a.data_bytes == SLOT_BYTES);
    assert(a.handle == MAP_HANDLE);
    assert(a.address == addr);

    FuxiCapStream s;
    memset(&s, 0, sizeof s);
    assert(fuxi_cap_begin(&s, BASE_ADDR, SLOT_BYTES, FUXI_CAP_SLOTS, MAP_HANDLE, AR_IID_CAP_SHMEM) == 1);
    uint32_t s0 = 0, s1 = 0, s2 = 0;
    assert(fuxi_cap_reserve(&s, 775u, &s0) == 1 && s0 == 0u);
    assert(fuxi_cap_reserve(&s, 776u, &s1) == 1 && s1 == 1u);
    assert(fuxi_cap_reserve(&s, 777u, &s2) == 1 && s2 == 2u);
    uint32_t out_slot = 99u;
    assert(fuxi_cap_complete(&s, &a, &out_slot) == 1);
    assert(out_slot == 2u);
    assert(s.rejected == 0u);
}

int main(void)
{
    test_constants();
    test_token_and_slot_validation();
    test_drift_resync_and_zeroing();
    test_multichannel_mic_ring();
    test_peak_i16();
    test_ar_parse_read_done_timestamp_not_offset();
    printf("fuxi_audio_capture_host: PASS\n");
    return 0;
}
