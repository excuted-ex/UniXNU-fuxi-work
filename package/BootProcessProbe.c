// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 13 (fuxi) live stall/CPU/memory/stack diagnostic snapshot over USB serial.
// Compiled with Mach private headers (osfmk/DEVELOPMENT/startup.o.json) by build-sheng-source-storage.py.
#include <kern/task.h>
#include <kern/thread.h>
#include <kern/simple_lock.h>
#include <kern/clock.h>
#include <kern/misc_protos.h>
#include <machine/machine_routines.h>
#include <arm/thread.h>
#include <vm/vm_map.h>
#if __has_include(<vm/vm_map_xnu.h>)
#include <vm/vm_map_xnu.h>
#endif
#include <ipc/ipc_space.h>
#include <ipc/ipc_port.h>
#include <pexpert/pexpert.h>
#include <string.h>
#if defined(__arm64e__)
#include <ptrauth.h>
#define FUXI_STRIP_PC(v) ((uint64_t)ptrauth_strip((void *)(uintptr_t)(v), ptrauth_key_return_address))
#else
#define FUXI_STRIP_PC(v) ((uint64_t)(v))
#endif

// Exact private BSD process ABI (do not mix BSD headers with Mach-private headers).
struct proc;
typedef struct proc *proc_t;
extern const char *proc_best_name(struct proc *);
extern int proc_pid(proc_t);
extern task_t proc_task(proc_t);
extern void proc_name(int pid, char *buf, int size);
extern void proc_iterate(unsigned, int (*)(proc_t, void *), void *, int (*)(proc_t, void *), void *);
extern uint64_t recount_thread_time_mach(struct thread *thread);
extern uint32_t vm_compressor_mode __attribute__((weak_import));
extern int memorystatus_freeze_enabled __attribute__((weak_import));
extern int vm_num_swap_files __attribute__((weak_import));
extern unsigned int memorystatus_frozen_count __attribute__((weak_import));
extern uint64_t memorystatus_thaw_count_since_boot __attribute__((weak_import));

#define PROC_RETURNED 0
#define PROC_ALLPROCLIST (1U << 0)
#define PROC_NOWAITTRANS (1U << 2)

#define FUXI_TOP_CPU 5
#define FUXI_TOP_MEM 5
#define FUXI_WATCHED 10
#define FUXI_PREV_SLOTS 2048
#define FUXI_PREV_PROBE 8
/* bsd_getthreadname fills MAXTHREADNAMESIZE (64) bytes and ignores the caller's
   buffer size: a 24-byte tname overflowed scan_proc's stack and tripped the
   kernel stack canary on the first top-CPU tick (t=45s, 14:02:57). */
#define FUXI_THREAD_NAME_MAX 64

static const char *const kWatchedProcs[FUXI_WATCHED] = {
	"SpringBoard",
	"backboardd",
	"InputUI",
	"kbd",
	"Spotlight",
	"Preferences",
	"audiomxd",
	"iconservicesagent",
	"AppStore",
	"amsaccountsd",
};

struct fuxi_prev_thr {
	uint64_t tid;
	uint64_t cpu;
	uint32_t gen;
};

struct fuxi_cpu_row {
	char name[18];
	int pid;
	uint64_t tid;
	uint64_t delta_mach;
	uint64_t pc;
	uint64_t fp;
	int64_t trap;
	unsigned state;
	int pri;
	char tname[FUXI_THREAD_NAME_MAX];
};

struct fuxi_mem_row {
	char name[18];
	int pid;
	uint64_t fp_bytes;
	unsigned threads;
};

struct fuxi_watch_row {
	int present;
	int pid;
	uint64_t fp_bytes;
	uint64_t proc_delta_mach;
	unsigned threads;
	unsigned running;
	unsigned slide;
	/* Main thread (first thread in task->threads) */
	int has_main;
	uint64_t main_tid;
	uint64_t main_delta_mach;
	unsigned main_state;
	int main_pri;
	unsigned main_hint;
	uint64_t main_wait_ev;
	uint64_t main_cont;
	uint64_t main_pc;
	uint64_t main_lr;
	uint64_t main_fp;
	char fx[64];
	int64_t main_trap;
	uint64_t main_opt;
	unsigned main_dest_port;
	unsigned main_rcv_port;
	int main_peer_pid;
	/* Hottest non-main thread in this watched process */
	int has_hot;
	uint64_t hot_tid;
	uint64_t hot_delta_mach;
	unsigned hot_state;
	int hot_pri;
	int64_t hot_trap;
	uint64_t hot_pc;
	uint64_t hot_lr;
	uint64_t hot_fp;
	/* High-priority / mutex-blocked threads (for diagnosing backboardd render-server deadlocks) */
	unsigned blk_count;
	uint64_t blk_tid[4];
	unsigned blk_state[4];
	int blk_pri[4];
	int64_t blk_trap[4];
	uint64_t blk_pc[4];
	uint64_t blk_lr[4];
	uint64_t blk_fp[4];
};

struct fuxi_snap_ctx {
	uint32_t gen;
	unsigned procs_seen;
	unsigned busy_tasks;
	struct fuxi_cpu_row top_cpu[FUXI_TOP_CPU];
	struct fuxi_mem_row top_mem[FUXI_TOP_MEM];
	struct fuxi_watch_row watched[FUXI_WATCHED];
};

static struct fuxi_prev_thr gPrevThr[FUXI_PREV_SLOTS];
static struct fuxi_snap_ctx gSnap;
static uint32_t gSnapGen;
static unsigned gSnapBusy;

static uint64_t
prev_thr_delta(uint64_t tid, uint64_t now_cpu, uint32_t gen)
{
	struct fuxi_prev_thr *slot = NULL;
	struct fuxi_prev_thr *spare = NULL;
	for (unsigned p = 0; p < FUXI_PREV_PROBE; ++p) {
		struct fuxi_prev_thr *cand = &gPrevThr[(tid + p) & (FUXI_PREV_SLOTS - 1)];
		if (cand->tid == tid) {
			slot = cand;
			break;
		}
		if (!spare && (!cand->tid || (uint32_t)(gen - cand->gen) > 2)) {
			spare = cand;
		}
	}
	uint64_t delta = 0;
	if (slot) {
		if (now_cpu >= slot->cpu) {
			delta = now_cpu - slot->cpu;
		}
		slot->cpu = now_cpu;
		slot->gen = gen;
	} else {
		struct fuxi_prev_thr *dst = spare ? spare : &gPrevThr[tid & (FUXI_PREV_SLOTS - 1)];
		dst->tid = tid;
		dst->cpu = now_cpu;
		dst->gen = gen;
	}
	return delta;
}

static void
insert_top_cpu(struct fuxi_snap_ctx *ctx, const struct fuxi_cpu_row *row)
{
	if (!row->delta_mach) {
		return;
	}
	for (unsigned i = 0; i < FUXI_TOP_CPU; ++i) {
		if (row->delta_mach > ctx->top_cpu[i].delta_mach) {
			for (unsigned j = FUXI_TOP_CPU - 1; j > i; --j) {
				ctx->top_cpu[j] = ctx->top_cpu[j - 1];
			}
			ctx->top_cpu[i] = *row;
			return;
		}
	}
}

static void
insert_top_mem(struct fuxi_snap_ctx *ctx, const char *name, int pid, uint64_t fp_bytes, unsigned nthreads)
{
	if (!fp_bytes) {
		return;
	}
	for (unsigned i = 0; i < FUXI_TOP_MEM; ++i) {
		if (fp_bytes > ctx->top_mem[i].fp_bytes) {
			for (unsigned j = FUXI_TOP_MEM - 1; j > i; --j) {
				ctx->top_mem[j] = ctx->top_mem[j - 1];
			}
			strlcpy(ctx->top_mem[i].name, name ? name : "?", sizeof(ctx->top_mem[i].name));
			ctx->top_mem[i].pid = pid;
			ctx->top_mem[i].fp_bytes = fp_bytes;
			ctx->top_mem[i].threads = nthreads;
			return;
		}
	}
}

static int
watched_index(const char *name)
{
	if (!name) {
		return -1;
	}
	for (unsigned i = 0; i < FUXI_WATCHED; ++i) {
		if (!strcmp(name, kWatchedProcs[i])) {
			return (int)i;
		}
	}
	return -1;
}

static uint64_t
mach_to_ms(uint64_t ticks)
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(ticks, &ns);
	return ns / 1000000ULL;
}


extern proc_t proc_find(int pid);
extern void bsd_getthreadname(void *uth, char *buffer);
extern int proc_rele(proc_t p);
extern vm_map_t get_task_map_reference(task_t);
extern void vm_map_deallocate(vm_map_t map);
extern kern_return_t vm_map_read_user(vm_map_t map, vm_map_address_t src_addr, void *dst_p, vm_size_t size);
static void
fuxi_print_user_stack(const char *name, int pid, uint64_t fp)
{
	proc_t p = proc_find(pid);
	if (!p) {
		return;
	}
	task_t task = proc_task(p);
	vm_map_t map = task ? get_task_map_reference(task) : NULL;
	if (map) {
		char line[400];
		int at = snprintf(line, sizeof(line), "[fuxi-ui]   %s[%d] stack:", name, pid);
		for (int depth = 0; depth < 14 && fp && !(fp & 0xf) && at < (int)sizeof(line) - 20; ++depth) {
			uint64_t frame[2] = {0, 0};
			if (vm_map_read_user(map, (vm_map_address_t)fp, frame, sizeof(frame)) != KERN_SUCCESS) {
				break;
			}
			const uint64_t ret = FUXI_STRIP_PC(frame[1]);
			if (!ret) {
				break;
			}
			at += snprintf(line + at, sizeof(line) - (size_t)at, " %llx", (unsigned long long)ret);
			if (frame[0] <= fp) {
				break;
			}
			fp = frame[0];
		}
		printf("%s\n", line);
		vm_map_deallocate(map);
	}
	proc_rele(p);
}

static int
scan_proc(proc_t p, void *arg)
{
	struct fuxi_snap_ctx *ctx = (struct fuxi_snap_ctx *)arg;
	const char *name = proc_best_name(p);
	const int pid = proc_pid(p);
	task_t task = proc_task(p);
	if (!task) {
		return PROC_RETURNED;
	}
	++ctx->procs_seen;

	const uint64_t fp_bytes = (pid > 0) ? get_task_phys_footprint(task) : 0ULL;
	const int widx = watched_index(name);

	if (!task_lock_try(task)) {
		++ctx->busy_tasks;
		return PROC_RETURNED;
	}

	const unsigned total_thr = (unsigned)task->thread_count;
	const unsigned slide = task->task_shared_region_slide;
	ipc_space_t space = NULL;
	vm_map_t map = NULL;
	if (widx >= 0) {
		if (task->itk_space) {
			space = task->itk_space;
			is_reference(space);
		}
		if (task->map) {
			map = task->map;
			vm_map_reference(map);
		}
	}

	struct fuxi_watch_row *wr = (widx >= 0) ? &ctx->watched[widx] : NULL;
	if (wr && !wr->present) {
		wr->present = 1;
		wr->pid = pid;
		wr->fp_bytes = fp_bytes;
		wr->threads = total_thr;
		wr->slide = slide;
		wr->main_peer_pid = -1;
	} else {
		wr = NULL;
	}

	unsigned visited = 0;
	thread_t thread;
	queue_iterate(&task->threads, thread, thread_t, task_threads) {
		if (visited++ >= 128) {
			break;
		}
		// fuxi: read without the thread's sched_lock. simple_lock_try on it panicked "Invalid spinlock" (lck_spin_try_lock_nopreempt,
		// locks_arm.c:343) on every boot with this snapshot enabled. The task lock held here keeps the thread on task->threads and its
		// memory alive; the fields are diagnostics only, so a torn value is acceptable.
		bool irq = ml_set_interrupts_enabled(false);
		const uint64_t tid = thread->thread_id;
		const unsigned st = (unsigned)thread->state;
		const int pri = thread->sched_pri;
		const unsigned hint = (unsigned)thread->block_hint;
		const uint64_t wait_ev = (uint64_t)thread->wait_event;
		const uint64_t cont = (uint64_t)thread->continuation;
		const uint64_t now_cpu = recount_thread_time_mach(thread);
		uint64_t pc = 0, lr = 0, fp = 0, opt = 0;
		int64_t trap = 0;
		unsigned dest_port = 0, rcv_port = 0;
		arm_saved_state_t *upcb = thread->machine.upcb;
		if (upcb && is_saved_state64(upcb)) {
			pc = FUXI_STRIP_PC((uint64_t)get_saved_state_pc(upcb));
			lr = FUXI_STRIP_PC((uint64_t)get_saved_state_lr(upcb));
			fp = (uint64_t)get_saved_state_fp(upcb);
			trap = (int64_t)get_saved_state_reg(upcb, 16);
			opt = (uint64_t)get_saved_state_reg(upcb, 1);
			dest_port = (unsigned)get_saved_state_reg(upcb, 3);
			rcv_port = (unsigned)(get_saved_state_reg(upcb, 5) >> 32);
		}
		ml_set_interrupts_enabled(irq);
		// Probe: the GPU addon plugin names a parked thread "fx ..." with its status bar hook state (build-fuxi-gpu-addon.py).
		if (wr) {
			void *uth = get_bsdthread_info(thread);
			if (uth) {
				char tname[FUXI_THREAD_NAME_MAX] = "";
				bsd_getthreadname(uth, tname);
				if (tname[0] == 'f' && tname[1] == 'x' && tname[2] == ' ') {
					strlcpy(wr->fx, tname, sizeof(wr->fx));
				}
			}
		}

		const uint64_t delta = prev_thr_delta(tid, now_cpu, ctx->gen);
		if (delta && !(st & TH_IDLE)) {
			struct fuxi_cpu_row crow;
			memset(&crow, 0, sizeof(crow));
			strlcpy(crow.name, name ? name : "?", sizeof(crow.name));
			crow.pid = pid;
			crow.tid = tid;
			crow.delta_mach = delta;
			crow.pc = pc ? pc : cont ? (uint64_t)VM_KERNEL_UNSLIDE(FUXI_STRIP_PC(cont)) : 0;	/* a kernel thread: where it goes on */
			crow.fp = fp;
			crow.trap = trap;
			crow.state = st;
			crow.pri = pri;
			if (fp) {
				void *uth = get_bsdthread_info(thread);
				if (uth) {
					bsd_getthreadname(uth, crow.tname);
				}
			}
			insert_top_cpu(ctx, &crow);
		}

		if (wr) {
			wr->proc_delta_mach += delta;
			if ((st & TH_RUN) && !(st & TH_IDLE)) {
				++wr->running;
			}
			if (visited == 1) {
				wr->has_main = 1;
				wr->main_tid = tid;
				wr->main_delta_mach = delta;
				wr->main_state = st;
				wr->main_pri = pri;
				wr->main_hint = hint;
				wr->main_wait_ev = wait_ev;
				wr->main_cont = cont;
				wr->main_pc = pc;
				wr->main_lr = lr;
				wr->main_fp = fp;
				wr->main_trap = trap;
				wr->main_opt = opt;
				wr->main_dest_port = dest_port;
				wr->main_rcv_port = rcv_port;
			} else {
				if (delta > wr->hot_delta_mach) {
					wr->has_hot = 1;
					wr->hot_tid = tid;
					wr->hot_delta_mach = delta;
					wr->hot_state = st;
					wr->hot_pri = pri;
					wr->hot_trap = trap;
					wr->hot_pc = pc;
					wr->hot_lr = lr;
					wr->hot_fp = fp;
				}
				if (widx == 1 && wr->blk_count < 4 && (trap == 301 || (pri >= 50 && trap != -47))) {
					unsigned bi = wr->blk_count++;
					wr->blk_tid[bi] = tid;
					wr->blk_state[bi] = st;
					wr->blk_pri[bi] = pri;
					wr->blk_trap[bi] = trap;
					wr->blk_pc[bi] = pc;
					wr->blk_lr[bi] = lr;
					wr->blk_fp[bi] = fp;
				}
			}
		}
	}

	task_unlock(task);

	if (wr && wr->has_main && wr->main_trap == -47 && wr->main_dest_port && space) {
		ipc_port_t port = IP_NULL;
		if (ipc_port_translate_send(space, wr->main_dest_port, &port) == KERN_SUCCESS) {
			if (ip_in_space(port, ipc_space_kernel)) {
				wr->main_peer_pid = 0;
			} else {
				wr->main_peer_pid = ipc_port_get_receiver_task_locked(port, NULL);
			}
			ip_mq_unlock(port);
		}
	}
	if (space) {
		is_release(space);
	}

	/* The main thread's user call chain is walked when the row is printed (fuxi_print_user_stack), so nothing
	 * is collected here: the walk costs a vm_map_read_user per frame and only a blocked main thread needs it. */
	if (map) {
		vm_map_deallocate(map);
	}

	insert_top_mem(ctx, name, pid, fp_bytes, total_thr);
	return PROC_RETURNED;
}

void fuxi_stall_diag_tick(unsigned sec);

void
fuxi_stall_diag_tick(unsigned sec)
{
	if (__atomic_exchange_n(&gSnapBusy, 1, __ATOMIC_ACQUIRE)) {
		return;
	}
	memset(&gSnap, 0, sizeof(gSnap));
	gSnap.gen = ++gSnapGen;
	proc_iterate(PROC_ALLPROCLIST | PROC_NOWAITTRANS, scan_proc, &gSnap, NULL, NULL);

	printf("\n[fuxi-snap t=%us] gen=%u procs=%u busy=%u\n",
	    sec, gSnap.gen, gSnap.procs_seen, gSnap.busy_tasks);

	/* Top 5 active CPU threads over the last interval (skipped on baseline gen==1) */
	if (gSnap.gen > 1) {
		for (unsigned i = 0; i < FUXI_TOP_CPU; ++i) {
			const struct fuxi_cpu_row *r = &gSnap.top_cpu[i];
			if (!r->delta_mach) {
				break;
			}
			const uint64_t ms = mach_to_ms(r->delta_mach);
			if (ms < 50) {
				break;
			}
			printf("[fuxi-top] #%u %s[%d] tid=%llu cpu=%llums st=0x%x pri=%d trap=%lld pc=0x%llx%s%s\n",
			    i + 1, r->name, r->pid, (unsigned long long)r->tid, (unsigned long long)ms,
			    r->state, r->pri, (long long)r->trap, (unsigned long long)r->pc,
			    r->tname[0] ? " thr=" : "", r->tname);
			/* Resolve the top CPU hogs while they are hot: the frame-pointer walk shows which
			   user loop (CoreImage prewarm, shortcut enumeration, render server) burns the core. */
			if (r->fp && r->pc && r->pc < 0xffff000000000000ULL) {
				fuxi_print_user_stack(r->name, r->pid, r->fp);
			}
		}
	}

	/* Top 5 memory processes */
	printf("[fuxi-mem]");
	for (unsigned i = 0; i < FUXI_TOP_MEM; ++i) {
		const struct fuxi_mem_row *m = &gSnap.top_mem[i];
		if (!m->fp_bytes) {
			break;
		}
		printf(" %s[%d]=%lluMB(%ut)",
		    m->name, m->pid, (unsigned long long)(m->fp_bytes >> 20), m->threads);
	}
	if (&vm_compressor_mode || &memorystatus_freeze_enabled || &vm_num_swap_files ||
	    &memorystatus_frozen_count || &memorystatus_thaw_count_since_boot) {
		printf(" | vm_comp=%u freeze=%d swap=%d frozen=%u thaw=%llu",
		    (&vm_compressor_mode) ? vm_compressor_mode : 0u,
		    (&memorystatus_freeze_enabled) ? memorystatus_freeze_enabled : -1,
		    (&vm_num_swap_files) ? vm_num_swap_files : -1,
		    (&memorystatus_frozen_count) ? memorystatus_frozen_count : 0u,
		    (&memorystatus_thaw_count_since_boot) ? (unsigned long long)memorystatus_thaw_count_since_boot : 0ULL);
	}
	printf("\n");

	/* Watched UI processes: main thread + peer resolution + user stack + hot helper thread */
	for (unsigned i = 0; i < FUXI_WATCHED; ++i) {
		const struct fuxi_watch_row *w = &gSnap.watched[i];
		if (!w->present) {
			continue;
		}
		char peer_buf[20] = "-";
		if (w->main_peer_pid == 0) {
			strlcpy(peer_buf, "kernel", sizeof(peer_buf));
		} else if (w->main_peer_pid > 0) {
			proc_name(w->main_peer_pid, peer_buf, sizeof(peer_buf));
			if (!peer_buf[0]) {
				strlcpy(peer_buf, "?", sizeof(peer_buf));
			}
		}
		const uint64_t proc_ms = (gSnap.gen > 1) ? mach_to_ms(w->proc_delta_mach) : 0ULL;
		const uint64_t main_ms = (gSnap.gen > 1) ? mach_to_ms(w->main_delta_mach) : 0ULL;
		printf("[fuxi-ui] %s[%d] fp=%lluMB thr=%u run=%u dcpu=%llums slide=0x%x | main st=0x%x pri=%d cpu=%llums trap=%lld opt=0x%llx dp=0x%x rp=0x%x peer=%s[%d] hint=%u ev=0x%llx pc=0x%llx lr=0x%llx\n",
		    kWatchedProcs[i], w->pid, (unsigned long long)(w->fp_bytes >> 20),
		    w->threads, w->running, (unsigned long long)proc_ms, w->slide,
		    w->main_state, w->main_pri, (unsigned long long)main_ms,
		    (long long)w->main_trap, (unsigned long long)w->main_opt,
		    w->main_dest_port, w->main_rcv_port,
		    peer_buf, w->main_peer_pid, w->main_hint,
		    (unsigned long long)w->main_wait_ev,
		    (unsigned long long)w->main_pc, (unsigned long long)w->main_lr);
		// Probe: the main thread's user call chain (frame records x29 -> {fp, lr}), read here without any lock held, to name what a
		// blocked main thread (Preferences waiting in mach_msg) waits for. Addresses are slid; subtract slide= to symbolize.
		if (w->fx[0]) {
			printf("[fuxi-ui]   %s[%d] %s\n", kWatchedProcs[i], w->pid, w->fx);
		}
		if (w->main_fp && w->main_trap == -47) {
			fuxi_print_user_stack(kWatchedProcs[i], w->pid, w->main_fp);
		}
		if (gSnap.gen > 1 && w->has_hot) {
			const uint64_t hot_ms = mach_to_ms(w->hot_delta_mach);
			if (hot_ms >= 200) {
				printf("[fuxi-ui]   %s[%d] hot tid=%llu st=0x%x pri=%d cpu=%llums trap=%lld pc=0x%llx lr=0x%llx\n",
				    kWatchedProcs[i], w->pid, (unsigned long long)w->hot_tid,
				    w->hot_state, w->hot_pri, (unsigned long long)hot_ms,
				    (long long)w->hot_trap, (unsigned long long)w->hot_pc,
				    (unsigned long long)w->hot_lr);
				if (w->hot_fp && (i == 1 || w->hot_trap == 301)) {
					fuxi_print_user_stack(kWatchedProcs[i], w->pid, w->hot_fp);
				}
			}
		}
		if (i == 1 && w->blk_count && gSnap.watched[0].present &&
		    gSnap.watched[0].main_trap == -47 && gSnap.watched[0].main_peer_pid == w->pid) {
			for (unsigned bi = 0; bi < w->blk_count; ++bi) {
				printf("[fuxi-ui]   backboardd[%d] blk#%u tid=%llu st=0x%x pri=%d trap=%lld pc=0x%llx lr=0x%llx\n",
				    w->pid, bi, (unsigned long long)w->blk_tid[bi],
				    w->blk_state[bi], w->blk_pri[bi], (long long)w->blk_trap[bi],
				    (unsigned long long)w->blk_pc[bi], (unsigned long long)w->blk_lr[bi]);
				if (w->blk_fp[bi]) {
					fuxi_print_user_stack("backboardd-blk", w->pid, w->blk_fp[bi]);
				}
			}
		}
	}

	__atomic_store_n(&gSnapBusy, 0, __ATOMIC_RELEASE);
}

// ---- kern.fuxi_stall: what the CPUs and the interface's threads do WHILE a frame is missing (fuxi_late only says that one was) ----
// Off by default; writing 1 to the sysctl starts it. A thread looks at the frame counter every 3 ms. When frames were coming, or a
// finger is on the panel, and none came for 14, 24, 40, 70 and 120 ms, it takes one sample; a gap that ends without a frame within
// 400 ms was the end of an animation and is dropped. Sample: "+ms", then for the render thread of backboardd (R), SpringBoard's main
// thread (S) and the main thread of the application in front (A) its state: r on a core, q waiting for a core, w<system call or trap>
// blocked; "cpu" lists the threads on the cores and "q" counts the threads waiting for one (all / priority 46 and up).
#include <kern/processor.h>
#include <kern/policy_internal.h>
#include <kern/kalloc.h>
#include <kern/sched_prim.h>
extern volatile uint32_t native_legacy_direct[];
extern volatile uint32_t native_touch_contacts __attribute__((weak_import));
extern kern_return_t kernel_thread_start(thread_continue_t, void *, thread_t *);

#define STALL_LINES 40
#define STALL_LINE 640
#define STALL_STEPS 5
#define STALL_CPUS 8
struct fuxi_stall_scan {
	thread_t on[STALL_CPUS];
	char cpu[STALL_CPUS][24];
	char who[3][28];                /* R, S, A */
	unsigned queued, queued_ui;
};
volatile int fuxi_stall_on;
static char (*gStallLine)[STALL_LINE];
static volatile unsigned gStallCount;
static volatile int gStallThread;
static struct fuxi_stall_scan gStallScan;

static void
stall_state(const struct fuxi_stall_scan *s, thread_t t, char *out, unsigned cap)
{
	const unsigned st = (unsigned)t->state;
	if (st & TH_RUN) {
		for (unsigned c = 0; c < STALL_CPUS; ++c) {
			if (s->on[c] == t) {
				snprintf(out, cap, "r%u/%d", c, (int)t->sched_pri);
				return;
			}
		}
		snprintf(out, cap, "q/%d", (int)t->sched_pri);
		return;
	}
	long long trap = 0;
	arm_saved_state_t *upcb = t->machine.upcb;
	if (upcb && is_saved_state64(upcb)) {
		trap = (long long)get_saved_state_reg(upcb, 16);
	}
	snprintf(out, cap, "w%lld/%u", trap, (unsigned)t->block_hint);
}

static int
stall_proc(proc_t p, void *arg)
{
	struct fuxi_stall_scan *s = (struct fuxi_stall_scan *)arg;
	task_t task = proc_task(p);
	const char *name = proc_best_name(p);
	const int pid = proc_pid(p);
	if (!task || pid <= 0) {
		return PROC_RETURNED;
	}
	const bool bb = strcmp(name, "backboardd") == 0, sb = strcmp(name, "SpringBoard") == 0;
	const bool front = !bb && !sb && proc_get_effective_task_policy(task, TASK_POLICY_ROLE) == TASK_FOREGROUND_APPLICATION;
	if (!task_lock_try(task)) {
		return PROC_RETURNED;
	}
	unsigned visited = 0;
	thread_t thread;
	queue_iterate(&task->threads, thread, thread_t, task_threads) {
		if (visited++ >= 128) {
			break;
		}
		/* Read without the thread's lock, as scan_proc does: the task lock keeps the thread in memory. */
		if (thread->state & TH_RUN) {
			unsigned c = 0;
			while (c < STALL_CPUS && s->on[c] != thread) {
				++c;
			}
			if (c < STALL_CPUS) {
				snprintf(s->cpu[c], sizeof(s->cpu[c]), "%.15s/%d", name, (int)thread->sched_pri);
			} else {
				++s->queued;
				s->queued_ui += thread->sched_pri >= 46;
			}
		}
		if (visited == 1 && (sb || (front && !s->who[2][0]))) {
			char *w = s->who[sb ? 1 : 2];
			const int n = sb ? 0 : snprintf(w, sizeof(s->who[2]), "%.10s:", name);
			stall_state(s, thread, w + n, (unsigned)(sizeof(s->who[2]) - (size_t)n));
		}
		if (bb && !s->who[0][0]) {
			void *uth = get_bsdthread_info(thread);
			char tname[FUXI_THREAD_NAME_MAX] = "";
			if (uth) {
				bsd_getthreadname(uth, tname);
			}
			if (strcmp(tname, "com.apple.coreanimation.display.primary") == 0) {
				stall_state(s, thread, s->who[0], sizeof(s->who[0]));
			}
		}
	}
	task_unlock(task);
	return PROC_RETURNED;
}

static int
stall_sample(unsigned ms, char *out, int cap)
{
	struct fuxi_stall_scan *s = &gStallScan;
	memset(s, 0, sizeof(*s));
	for (unsigned c = 0; c < STALL_CPUS; ++c) {
		processor_t pr = processor_array[c];
		s->on[c] = pr ? pr->active_thread : THREAD_NULL;
	}
	proc_iterate(PROC_ALLPROCLIST | PROC_NOWAITTRANS, stall_proc, s, NULL, NULL);
	int at = snprintf(out, (size_t)cap, " +%u R=%s S=%s A=%s q=%u/%u cpu=", ms, s->who[0], s->who[1], s->who[2], s->queued, s->queued_ui);
	/* Two samples name the cores' threads, the others would not fit in the line. */
	for (unsigned c = 0; (ms < 30) && c < STALL_CPUS && at < cap - 26; ++c) {
		at += snprintf(out + at, (size_t)(cap - at), "%s%s", c ? "," : "", s->cpu[c][0] ? s->cpu[c] : "-");
	}
	return at < cap ? at : cap - 1;
}

static void
stall_thread(void *parameter, wait_result_t result)
{
#pragma unused(parameter, result)
	static const unsigned kStep[STALL_STEPS] = {14, 24, 40, 70, 120};
	static char line[STALL_LINE];
	uint32_t frames = native_legacy_direct[0];
	uint64_t last = mach_absolute_time();
	unsigned step = 0, streak = 0;
	bool down = false;
	int at = 0;
	while (fuxi_stall_on) {
		const uint32_t now_frames = native_legacy_direct[0];
		const uint64_t now = mach_absolute_time();
		const bool finger = &native_touch_contacts != NULL && native_touch_contacts != 0;
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(now - last, &ns);
		/* A finger that lands on a still screen: the gap counts from the touch. */
		if (finger && !down && now_frames == frames && ns > 100000000ull) {
			last = now;
			ns = 0;
			step = 0;
			at = 0;
		}
		down = finger;
		const unsigned ms = (unsigned)(ns / 1000000ull);
		if (now_frames != frames) {
			if (at > 0 && ms < 400) {
				const unsigned n = gStallCount;
				snprintf(gStallLine[n % STALL_LINES], STALL_LINE, "%u ms%s%s", ms, finger ? " finger" : "", line);
				__atomic_store_n(&gStallCount, n + 1, __ATOMIC_RELEASE);
			}
			streak = ms <= 20 ? streak + 1 : 1;
			frames = now_frames;
			last = now;
			step = 0;
			at = 0;
		} else if (step < STALL_STEPS && ms >= kStep[step] && (step || streak >= 3 || finger)) {
			at += stall_sample(ms, line + at, STALL_LINE - 20 - at);
			++step;
		}
		assert_wait_timeout((event_t)&gStallThread, THREAD_UNINT, ms > 500 && !finger ? 20 : 3, NSEC_PER_MSEC);
		thread_block(THREAD_CONTINUE_NULL);
	}
	__atomic_store_n(&gStallThread, 0, __ATOMIC_RELEASE);
	thread_terminate(current_thread());
}

int fuxi_stall_set(int on);
int
fuxi_stall_set(int on)
{
	fuxi_stall_on = on != 0;
	if (!on || __atomic_exchange_n(&gStallThread, 1, __ATOMIC_ACQ_REL)) {
		return 0;
	}
	thread_t thread = THREAD_NULL;
	if (!gStallLine) {
		gStallLine = (char (*)[STALL_LINE])kalloc_data(STALL_LINES * STALL_LINE, Z_WAITOK | Z_ZERO);
	}
	if (!gStallLine || kernel_thread_start(stall_thread, NULL, &thread) != KERN_SUCCESS) {
		__atomic_store_n(&gStallThread, 0, __ATOMIC_RELEASE);
		return -1;
	}
	thread_deallocate(thread);
	return 0;
}

/* The stalls recorded so far, newest first. */
unsigned fuxi_stall_row(char *out, unsigned cap);
unsigned
fuxi_stall_row(char *out, unsigned cap)
{
	const unsigned n = __atomic_load_n(&gStallCount, __ATOMIC_ACQUIRE);
	int at = snprintf(out, cap, "on=%d stalls=%u\n", fuxi_stall_on, n);
	for (unsigned i = 0; gStallLine && i < n && i < STALL_LINES && at < (int)cap - STALL_LINE - 8; ++i) {
		at += snprintf(out + at, cap - (unsigned)at, "#%u %s\n", n - i, gStallLine[(n - 1 - i) % STALL_LINES]);
	}
	return (unsigned)at;
}

// ---- kern.fuxi_wakes: how often each kernel thread was put on a core since the start ("id switches milliseconds code name") ----
// Two reads some seconds apart tell who keeps the cores awake. "code" is where the thread goes on, without the slide, for the nameless.
unsigned fuxi_wakes_row(char *out, unsigned cap);
unsigned
fuxi_wakes_row(char *out, unsigned cap)
{
	unsigned at = 0;
	thread_t thread;
	task_lock(kernel_task);
	queue_iterate(&kernel_task->threads, thread, thread_t, task_threads) {
		char name[FUXI_THREAD_NAME_MAX] = "";
		void *uth = get_bsdthread_info(thread);
		const thread_continue_t code = thread->continuation;
		if (thread->c_switch < 64) {
			continue;
		}
		if (uth) {
			bsd_getthreadname(uth, name);
		}
		if (cap - at < 72 + sizeof(name)) {
			break;
		}
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(recount_thread_time_mach(thread), &ns);
		at += (unsigned)snprintf(out + at, cap - at, "%llu %u %llu %llx %s\n", (unsigned long long)thread->thread_id, thread->c_switch, ns / 1000000ull,
		    code ? (unsigned long long)VM_KERNEL_UNSLIDE((uintptr_t)ptrauth_strip((void *)(uintptr_t)code, ptrauth_key_function_pointer)) : 0ull, name);
	}
	task_unlock(kernel_task);
	return at;
}
