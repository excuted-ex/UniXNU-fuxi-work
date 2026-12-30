#!/usr/bin/env python3
"""Host test of sheng_small_note and sheng_small_tick (patches/xnu/fuxi-small-cores.patch) against a small model of the thread groups."""
import pathlib
import subprocess
import tempfile

PATCH = pathlib.Path(__file__).resolve().parent.parent / 'patches/xnu/fuxi-small-cores.patch'

MOCK = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define TUNABLE_WRITEABLE(t, n, s, d) t n = d
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define os_atomic_max(p, v, o) (*(p) = MAX(*(p), (v)))
#define os_atomic_add(p, v, o) (*(p) += (v))
#define os_atomic_xchg(p, v, o) ({ typeof(*(p)) old_ = *(p); *(p) = (v); old_; })
typedef int sched_bucket_t; typedef int pset_id_t;
enum { TH_BUCKET_FIXPRI, TH_BUCKET_SHARE_FG, TH_BUCKET_SHARE_IN, TH_BUCKET_SHARE_DF, TH_BUCKET_SHARE_UT, TH_BUCKET_SHARE_BG, TH_BUCKET_SCHED_MAX };
#define BASEPRI_RTQUEUES 97
#define THREAD_GROUP_FLAGS_APPLICATION 0x2
#define THREAD_GROUP_FLAGS_CRITICAL 0x4
#define THREAD_GROUP_FLAGS_UI_APP 0x100
#define SCHED_PERFCONTROL_PREFERRED_PSET_MIGRATE_RUNNING 1
#define SCHED_PERFCONTROL_PREFERRED_PSET_MIGRATE_RUNNABLE 2
struct thread_group { uint32_t tg_flags; uint16_t tg_small_peak[6]; uint32_t tg_small_sum[6]; uint8_t tg_small_quiet[6], tg_small_on; int pset[6], options; };
struct thread { sched_bucket_t th_sched_bucket; int sched_pri; struct thread_group *tg; }; typedef struct thread *thread_t;
static struct thread_group groups[4]; static int locked; static uint64_t clock_ns;
static struct { int pset_id; } boot_pset, *sched_boot_pset = &boot_pset;
#define thread_group_get(t) ((t)->tg)
#define lck_mtx_lock(l) (assert(!locked), locked = 1)
#define lck_mtx_unlock(l) (locked = 0)
#define qe_foreach_element(tg, q, c) for (tg = groups; tg < groups + 4; tg++)
static uint64_t mach_absolute_time(void) { return clock_ns; }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *abs) { *abs = ns; }
pset_id_t sheng_edge_default_pset(sched_bucket_t b) { return b >= TH_BUCKET_SHARE_UT ? 0 : 1; }
static void sched_edge_tg_preferred_pset_change(struct thread_group *tg, pset_id_t *p, int options) { memcpy(tg->pset, p, sizeof(tg->pset)); tg->options = options; }
'''

TEST = r'''
static void pass(thread_t t, int n, uint32_t demand) {      /* n passes of 32 ms, one window each 8 ms */
    while (n--) { for (int i = 0; i < 4; i++) sheng_small_note(t, demand, demand); clock_ns += 32000000; sheng_small_tick(); }
}
int main(void) {
    for (int g = 0; g < 4; g++) for (int b = 0; b < 6; b++) groups[g].pset[b] = sheng_edge_default_pset(b);
    struct thread df = {TH_BUCKET_SHARE_DF, 31, &groups[0]}, fix = {TH_BUCKET_FIXPRI, 81, &groups[1]}, app = {TH_BUCKET_SHARE_FG, 47, &groups[2]}, rt = {TH_BUCKET_FIXPRI, 97, &groups[1]};
    groups[2].tg_flags = THREAD_GROUP_FLAGS_APPLICATION; clock_ns = 1000000000;
    pass(&df, 20, 50); assert(groups[0].pset[3] == 1);                          /* off: nothing moves */
    sheng_small_rule = 1;
    pass(&df, 5, 50); assert(groups[0].pset[3] == 1);                           /* not at once */
    pass(&df, 6, 50); assert(groups[0].pset[3] == 0 && groups[0].options == 0); /* light: E */
    assert(groups[0].pset[0] == 1);                                             /* rule 1 leaves fixed priority alone */
    pass(&df, 3, 160); assert(groups[0].pset[3] == 0);                          /* between the limits: stays */
    pass(&df, 1, 260); assert(groups[0].pset[3] == 1 && groups[0].options == 3);/* too heavy: back in one pass, with its threads */
    pass(&df, 20, 150); assert(groups[0].pset[3] == 1);                         /* between the limits: stays on P */
    sheng_small_rule = 2;
    pass(&fix, 12, 60); assert(groups[1].pset[0] == 0);                         /* system threads under rule 2 */
    pass(&rt, 1, 5); assert(groups[1].pset[0] == 1);                            /* a realtime thread keeps its group on P */
    pass(&app, 12, 20); assert(groups[2].pset[1] == 1);                         /* an application's foreground threads stay */
    pass(&df, 12, 50); assert(groups[0].pset[3] == 0);
    for (int i = 0; i < 40; i++) sheng_small_note(&df, 50, 50);                 /* ten such threads: 500 of 840, above the budget */
    clock_ns += 32000000; sheng_small_tick(); assert(groups[0].pset[3] == 1);
    pass(&df, 12, 50); assert(groups[0].pset[3] == 0);
    sheng_small_rule = 0; clock_ns += 32000000; sheng_small_tick();
    for (int g = 0; g < 4; g++) for (int b = 0; b < 6; b++) assert(groups[g].pset[b] == sheng_edge_default_pset(b)); /* off again: as before */
    uint32_t in = sheng_small_stat[2]; clock_ns += 32000000; sheng_small_tick(); assert(in == sheng_small_stat[2] && sheng_small_stat[0] == 0 && !locked);
    puts("small cores: ok"); return 0;
}
'''


def main():
    lines = PATCH.read_text().split('diff --git a/osfmk/kern/thread_group.c', 1)[1].splitlines()
    added = '\n'.join(line[1:] for line in lines if line.startswith('+') and not line.startswith('+++'))
    code = added[added.index('#define SHENG_SMALL_PASS_NS'):added.rindex('#endif /* __AMP__ */')]
    with tempfile.TemporaryDirectory() as tmp:
        source = pathlib.Path(tmp) / 'small.c'
        source.write_text(MOCK + code.replace('extern pset_id_t sheng_edge_default_pset(sched_bucket_t bucket);', '') + TEST)
        subprocess.run(['cc', '-std=gnu17', '-Wall', '-Werror', '-fsanitize=address,undefined', str(source), '-o', tmp + '/small'], check=True)
        subprocess.run([tmp + '/small'], check=True)


if __name__ == '__main__':
    main()
