/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef BOOT_LATENCY_TRACE_H
#define BOOT_LATENCY_TRACE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Minimal inline no-op stub for fuxi: boot latency ring is not linked on fuxi. */
static inline void boot_latency_record(uint32_t kind, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    (void)kind; (void)a; (void)b; (void)c; (void)d; (void)e; (void)f;
}
static inline void boot_latency_start(void) {}
static inline void boot_latency_sb_target(uint64_t tid) { (void)tid; }
static inline void boot_latency_pmu(int pid, uint64_t tid, uint64_t abs, uint32_t cpu, uint32_t switches, uint32_t status, const uint32_t counts[2]) {
    (void)pid; (void)tid; (void)abs; (void)cpu; (void)switches; (void)status; (void)counts;
}
static inline int boot_latency_enabled(void) { return 0; }
static inline void boot_latency_fault_drain(void) {}
static inline uint32_t boot_latency_snapshot(void *out, uint32_t bytes) { (void)out; (void)bytes; return 0u; }
#ifdef __cplusplus
}
#endif
#endif
