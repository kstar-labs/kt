#ifndef TASK_LAB_CPU_H
#define TASK_LAB_CPU_H

#include "arch.h"
#include "latency.h"
#include "list.h"
#include "sched_prio.h"
#include "spinlock.h"
#include "types.h"

#if ARCH_X86_64
#include "arch/x86_64/cpu.h"
#else
#error "Unsupported architecture"
#endif

/*
 * Per-CPU control block.
 *
 * `self` MUST be the first member: this_cpu() reads the pointer stored at
 * GS:0, and IA32_GS_BASE points at this object.  The fields that are read
 * by other CPUs go through include/atomic.h; per-CPU state itself must
 * never be replaced by a global variable.  IA32_GS_BASE must be initialized
 * before any code that uses this_cpu(), including the console spinlock.
 */
#define MAX_CPUS 8U

#ifndef CONFIG_SMP_CPUS
#define CONFIG_SMP_CPUS 1U
#endif

#if CONFIG_SMP_CPUS < 1 || CONFIG_SMP_CPUS > MAX_CPUS
#error "CONFIG_SMP_CPUS must be between 1 and MAX_CPUS"
#endif

struct task;

struct cpu {
    struct cpu *self;
    uint32_t cpu_index;
    uint32_t apic_id;

    /*
     * Phase 3/6/7a/7c scheduler state.  current/idle are per-CPU task pointers;
     * runq is the fair-class run queue (list of task.links.run) ordered by
     * vruntime and holds READY non-idle tasks.  Other scheduler classes may
     * add their own queues; task.sched.on_rq is the generic membership flag.  The
     * idle task is never enqueued.  rq_lock protects class queues,
     * current/idle, task state transitions owned by this CPU and the
     * per-CPU sleep queue; sleepq contains BLOCKED tasks with active tick
     * timeouts (task.links.sleep).  finish_task is the previous task whose
     * context switch has not yet been signed off by the next task; it is
     * why READY migration must check task.cpu.switching_out.  All of this is
     * initialized by sched_init().
     */
    spinlock_t rq_lock;
    struct task *current;
    struct task *idle_task;
    struct task *finish_task; /* previous task not yet signed off */
    list_t runq;             /* fair run queue (vruntime ordered) */
    list_t rt_queue[SCHED_RT_PRIO_LEVELS]; /* phase 8: RT FIFO/RR queues */
    uint64_t rt_bitmap[(SCHED_RT_PRIO_LEVELS + 63U) / 64U];
    list_t sleepq;
    list_t hrtimerq;         /* BLOCKED tasks with high-res ns deadlines */

    uint32_t online;
    uint32_t self_ok;
    uint32_t ipi_count;
    uint32_t spurious_count;
    uint32_t idle_count;
    uint32_t breakpoint_count;

    /*
     * Phase 4 timer/trap scheduling.  irq_depth counts active trap
     * dispatch (so the scheduler can reject calls from IRQ context);
     * timer_ticks is incremented by the timer ISR; the ISR sets
     * need_resched only when the current class tick hook/event asks, which
     * the trap-return path consumes.  trap_sched_count counts scheduling
     * decisions made by that return path.
     */
    uint32_t irq_depth;
    uint32_t need_resched;
    uint32_t timer_ticks;
    uint32_t trap_sched_count;
    uint32_t resched_ipi_count;

    /* Phase 8a high-resolution timer state. */
    uint64_t timer_next_tick_ns;   /* absolute next 1kHz tick deadline */
    uint64_t timer_armed_deadline_ns; /* last programmed abs deadline */
    uint32_t timer_oneshot;        /* 1: LAPIC TSC-deadline one-shot mode */

    struct latency_stats latency;  /* always-on wake/tick/timerlat stats */
};

extern struct cpu cpus[MAX_CPUS];

/* Establish GS-based per-CPU addressing for the calling CPU. */
void cpu_init_local(uint32_t cpu_index);

/* Finish BSP setup after the IDT is loaded (LAPIC, APIC ID, online). */
void cpu_init_bsp(void);

/*
 * Select whether APs initialize a scheduler + idle task + LAPIC timer.
 * The flag must be set before smp_start_secondaries().  Single-core
 * selftests leave it disabled so APs keep the phase 1a direct idle loop.
 */
void smp_set_ap_scheduler(bool enable);

/* Bring up cpus[1..CONFIG_SMP_CPUS-1] and wait for each to report online. */
void smp_start_secondaries(void);

/* AP C entry, called by the low-memory trampoline with the AP's index. */
NORETURN void cpu_ap_entry(uint32_t cpu_index);

/* Never returns: enable interrupts and wait in the per-CPU idle loop. */
NORETURN void cpu_idle_loop(void);

#endif /* TASK_LAB_CPU_H */
