#!/usr/bin/env python3
"""Host test of the demand and frame rules of patches/xnu/fuxi-walt-demand.patch against one model CPU."""
import pathlib
import subprocess
import tempfile

PATCH = pathlib.Path(__file__).resolve().parent.parent / 'patches/xnu/fuxi-walt-demand.patch'

MOCK = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define NSEC_PER_USEC 1000ULL
#define __AMP__ 1
#define CONFIG_SCHED_EDGE 1
#define os_atomic_load(p, o) (*(p))
#define os_atomic_store(p, v, o) (*(p) = (v))
#define TH_IDLE 0x80
#define BASEPRI_DEFAULT 31
#define WORK_INTERVAL_TYPE_MASK 0xF0000000u
#define WORK_INTERVAL_TYPE_CA_CLIENT 0x40000000u
struct thread { int base_pri, state; bool th_walt_big; uint8_t th_walt_at, th_walt_buckets[16];
    uint16_t th_walt_demand, th_walt_hist[5], th_walt_pred, th_walt_mask, th_walt_frame_peak;
    uint32_t th_walt_active, th_walt_frame_sum, th_walt_frame_length, th_walt_sum; uint64_t th_walt_frame_window, th_walt_window, th_walt_mark; };
typedef struct thread *thread_t; typedef int spl_t;
#define THREAD_NULL ((thread_t)0)
struct processor { int cpu_id; }; typedef struct processor *processor_t;
static struct processor cpu3 = {3}; static thread_t running; static uint64_t now_ns; static int moves;
static int sheng_edge_gpu_render_boost = 1;
#define current_processor() (&cpu3)
#define __unused __attribute__((unused))
#define current_thread() running
#define mach_absolute_time() now_ns
#define nanoseconds_to_absolutetime(n, p) (*(p) = (n))
#define absolutetime_to_nanoseconds(a, p) (*(p) = (a))
#define splsched() 0
#define splx(s) (void)(s)
#define thread_lock(t) (void)(t)
#define thread_unlock(t) (void)(t)
static void sheng_walt_move(processor_t p, thread_t t) { (void)p; moves += t->th_walt_big; }
'''

TEST = r'''
static unsigned raised; static void raise_to(unsigned c, uint32_t d) { assert(c == 3); raised = d; }
static struct thread idle = {0, TH_IDLE};
static void wake(thread_t t) { running = &idle; sheng_walt_switch(&cpu3, t); running = t; }   /* from the idle thread, as in the kernel */
static void run(thread_t t, uint64_t ms) { wake(t); while (ms--) { now_ns += 1000000; sheng_walt_account(t, now_ns); } }
static void frame(thread_t t, uint64_t ms) {       /* ms of work in a frame of 8 ms, then a pause */
    const uint64_t start = now_ns; wake(t);
    sheng_walt_frame(false, start, start + 8000000, WORK_INTERVAL_TYPE_CA_CLIENT); run(t, ms);
    sheng_walt_frame(true, start, start + 8000000, WORK_INTERVAL_TYPE_CA_CLIENT); now_ns = start + 16000000;
}
int main(void) {
    struct thread light = {47}, heavy = {47}, ui = {47}, low = {20}; now_ns = 8000000000;
    sheng_walt_raise_hook = raise_to; running = &idle; sheng_walt_account(&idle, now_ns);
    frame(&ui, 2); assert(ui.th_walt_frame_peak == 0 && !ui.th_walt_big && moves == 0 && raised == 0);     /* rule 1: reports are ignored */
    sheng_edge_gpu_render_boost = 2;
    frame(&ui, 2); assert(ui.th_walt_big && moves > 0 && ui.th_walt_frame_peak > 190 && ui.th_walt_frame_peak < 240);  /* 2 of 8 ms on gold = 214 */
    run(&light, 2); now_ns += 16000000; run(&light, 1); assert(!light.th_walt_big);                         /* fits a gold core */
    run(&heavy, 24); assert(heavy.th_walt_demand > 840 && heavy.th_walt_big && raised > 200);               /* a gold core is full */
    frame(&low, 4); assert(!low.th_walt_big);                                                               /* background never */
    sheng_walt_frame_prime = 0; frame(&ui, 2); frame(&ui, 2); assert(!ui.th_walt_big);                      /* by demand alone */
    frame(&ui, 8); assert(ui.th_walt_big && ui.th_walt_frame_peak > 840);                                   /* an expensive frame */
    const uint32_t peak = ui.th_walt_frame_peak; for (int i = 0; i < 20; i++) frame(&ui, 1);
    assert(ui.th_walt_frame_peak < peak && ui.th_walt_frame_peak > peak / 2);                               /* fades slowly */
    now_ns += 600000000; run(&ui, 1); assert(ui.th_walt_frame_peak == 1);                                   /* gone after 0.5 s */
    running = &light; sheng_walt_frame(false, 5, 3, WORK_INTERVAL_TYPE_CA_CLIENT); assert(light.th_walt_frame_length == 0);   /* nonsense times */
    puts("walt frames: ok"); return 0;
}
'''

added = '\n'.join(l[1:] for l in PATCH.read_text().splitlines() if l.startswith('+') and not l.startswith('+++'))
body = added[added.index('#define SHENG_WALT_WINDOW_NS'):added.index('/* The running thread belongs on the prime core')]
frame = added[added.index('/*\n * Start or end of a frame'):added.index('/* The next tick of a CPU')]
body = body[:body.rindex('#endif')]
with tempfile.TemporaryDirectory() as d:
    src = pathlib.Path(d, 'walt.c')
    src.write_text(MOCK + body + frame + TEST)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-missing-field-initializers', '-fsanitize=address,undefined', '-o', d + '/walt', str(src)], check=True)
    subprocess.run([d + '/walt'], check=True)
