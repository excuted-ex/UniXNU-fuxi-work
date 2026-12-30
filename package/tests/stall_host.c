// Host test of the stall recorder at the end of BootProcessProbe.c (kern.fuxi_stall): a made-up frame counter, clock and process list.
// cc -std=gnu11 -Wall -Werror -o t stall_host.c && ./t (scripts/test-stall-recorder.py extracts the code into stall_code.inc).
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TH_WAIT 1
#define TH_RUN 4
#define PROC_RETURNED 0
#define PROC_ALLPROCLIST 1U
#define PROC_NOWAITTRANS 4U
#define FUXI_THREAD_NAME_MAX 64
#define TASK_POLICY_ROLE 1
#define TASK_FOREGROUND_APPLICATION 1
#define THREAD_NULL ((thread_t)0)
#define THREAD_UNINT 0
#define THREAD_CONTINUE_NULL 0
#define KERN_SUCCESS 0
#define NSEC_PER_MSEC 1000000u
#define Z_WAITOK 0
#define Z_ZERO 0
typedef int kern_return_t, wait_result_t;
typedef void *event_t;
typedef struct {uint64_t x[32];} arm_saved_state_t;
typedef struct thread {int state; int sched_pri; unsigned block_hint; struct {arm_saved_state_t *upcb;} machine; const char *name; struct thread *next;} *thread_t;
typedef void (*thread_continue_t)(void *, wait_result_t);
typedef struct task {thread_t threads; int role;} *task_t;
typedef struct proc {const char *name; int pid; struct task task;} *proc_t;
typedef struct {thread_t active_thread;} *processor_t;
static struct proc procs[4];
static processor_t processor_array[8];
static uint64_t now_ns;
volatile uint32_t native_legacy_direct[16], native_touch_contacts;
static void tick(void);
#define queue_iterate(head, elt, type, field) for ((elt) = *(head); (elt); (elt) = (elt)->next)
#define is_saved_state64(s) 1
#define get_saved_state_reg(s, n) ((s)->x[n])
static task_t proc_task(proc_t p) {return &p->task;}
static const char *proc_best_name(proc_t p) {return p->name;}
static int proc_pid(proc_t p) {return p->pid;}
static int proc_get_effective_task_policy(task_t t, int f) {(void)f; return t->role;}
static bool task_lock_try(task_t t) {(void)t; return true;}
static void task_unlock(task_t t) {(void)t;}
static void *get_bsdthread_info(thread_t t) {return t;}
static void bsd_getthreadname(void *u, char *o) {strcpy(o, ((thread_t)u)->name);}
static void proc_iterate(unsigned f, int (*fn)(proc_t, void *), void *a, void *b, void *c)
{(void)f; (void)b; (void)c; for (int i = 0; i < 4; ++i) fn(&procs[i], a);}
static uint64_t mach_absolute_time(void) {return now_ns;}
static void absolutetime_to_nanoseconds(uint64_t a, uint64_t *n) {*n = a;}
static void assert_wait_timeout(event_t e, int i, unsigned t, unsigned s) {(void)e; (void)i; now_ns += (uint64_t)t * s;}
static void thread_block(int c) {(void)c; tick();}
static thread_t current_thread(void) {return 0;}
static void thread_terminate(thread_t t) {(void)t;}
static void thread_deallocate(thread_t t) {(void)t;}
static void *kalloc_data(size_t n, int f) {(void)f; return calloc(1, n);}
static thread_continue_t entry;
static kern_return_t kernel_thread_start(thread_continue_t f, void *p, thread_t *t) {(void)p; (void)t; entry = f; return 0;}
#include "stall_code.inc"
static unsigned at;      // ms of the script
static void tick(void)
{
    static uint64_t shown; at = (unsigned)(now_ns / 1000000u);
    const bool gap1 = at >= 200 && at < 260, still = at >= 400 && at < 1100, tap = at >= 1100 && at < 1190;
    native_touch_contacts = at >= 1100;
    if (!gap1 && !still && !tap && now_ns - shown >= 8000000u) {++native_legacy_direct[0]; shown = now_ns;}
    if (at > 1400) fuxi_stall_on = 0;
}
int main(void)
{
    static arm_saved_state_t mach; mach.x[16] = (uint64_t)-47;
    static struct thread r = {TH_RUN, 63, 0, {0}, "com.apple.coreanimation.display.primary", 0}, s = {TH_WAIT, 47, 5, {&mach}, "", 0},
        a = {TH_RUN, 47, 0, {0}, "", 0}, d = {TH_RUN, 4, 0, {0}, "", 0};
    procs[0] = (struct proc){"backboardd", 70, {&r, 0}}; procs[1] = (struct proc){"SpringBoard", 29, {&s, 1}};
    procs[2] = (struct proc){"Weather", 300, {&a, 1}}; procs[3] = (struct proc){"dasd", 85, {&d, 0}};
    static struct {thread_t active_thread;} cpu[8]; cpu[2].active_thread = &r; cpu[5].active_thread = &d;
    for (int i = 0; i < 8; ++i) processor_array[i] = (processor_t)&cpu[i];
    assert(fuxi_stall_set(1) == 0 && entry); entry(0, 0);
    static char out[32768]; assert(fuxi_stall_row(out, sizeof out) < sizeof out); puts(out); fflush(stdout);
    assert(strstr(out, "stalls=2") && strstr(out, "#2 ") && strstr(out, " finger"));   // the gap and the tap; the 700 ms rest is no stall
    assert(strstr(out, "R=r2/63 S=w-47/5 A=Weather:q/47 q=1/1") && strstr(out, "dasd/4") && strstr(out, "+42"));
    return 0;
}
