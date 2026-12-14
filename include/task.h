#ifndef TASK_LAB_TASK_H
#define TASK_LAB_TASK_H

#include "list.h"
#include "sched_prio.h"
#include "types.h"

/*
 * Kernel task and context-switch primitives.
 *
 * Phase 2 introduced the static task/stack pools and manual two-task
 * switching.  Phase 3 adds per-CPU run queues and the cooperative scheduler
 * (see sched.h); task_switch_raw() is the scheduler's low-level switch,
 * while task_switch() remains the state-checked manual helper used by the
 * phase 2 selftest.
 *
 * Phase 4 adds timer preemption; phase 5 adds per-task preempt_count (see
 * preempt.h/spinlock.h); phase 6 adds BLOCKED tasks, wait nodes and
 * sleep-timeout state; phase 7a adds a scheduler-class pointer, fair weight /
 * vruntime accounting, per-task run ticks and READY/BLOCKED
 * task_set_affinity() support.  Phase 7c adds pinned/unpinned migration and
 * CPU_AFFINITY_ANY.  A task owns a kernel stack and a saved stack pointer.
 * Mutable state is grouped into cpu/sched/pi/wait/timing/links/exit
 * sub-structs; the context-switch stack pointers and identity fields stay
 * top-level.  The task lifecycle adds TASK_STATE_DEAD: task_exit() switches
 * away, and task_join() waits for the switch-out sign-off before reusing the
 * fixed stack/slot.  Task entry may return; task_bootstrap() then exits with
 * status 0.
 * `sp` MUST be the first field: arch/x86_64/switch.S stores the outgoing
 * context at offset 0.  The switch itself saves/restores the x86_64
 * callee-saved GPRs (rbx, rbp, r12-r15) and RSP; it runs with IF=0, so the
 * caller must save/restore interrupt flags at its API boundary.  New tasks
 * start with IF enabled.  RFLAGS, FPU/SIMD and FS/GS are not switched.
 */
struct wait_queue;
struct sched_class;
struct rt_mutex;

/*
 * "Any CPU" / unpinned sentinel accepted by task_set_affinity().  A task
 * never stores this value in cpu.affinity: the field always names the CPU
 * where the task is currently queued/running/blocked, while cpu.pinned says
 * whether the scheduler may move it.
 */
#define CPU_AFFINITY_ANY ((uint32_t)0xFFFFFFFFU)

enum task_state {
    TASK_STATE_NEW = 0, /* free slot in the static pool / unstarted task */
    TASK_STATE_READY,   /* runnable; normally queued on its CPU run queue */
    TASK_STATE_RUNNING, /* currently running on its affinity CPU */
    TASK_STATE_BLOCKED, /* sleeping; not on CPU and not on a run queue */
    TASK_STATE_DEAD     /* exited zombie; waiting for task_join() to reap */
};

/* CPU placement and context-switch handshake state. */
struct task_cpu_state {
    uint32_t affinity;       /* current CPU; never CPU_AFFINITY_ANY */
    bool pinned;             /* false: fair placement may migrate it */
    bool on_cpu;             /* currently the affinity CPU's current task */
    bool wake_pending;       /* woken while still on_cpu in BLOCKED state */
    bool switching_out;      /* switch-out not yet signed off */
};

/* Scheduler-class membership and fair/RT accounting. */
struct task_sched_state {
    const struct sched_class *class; /* RT/fair/idle policy object */
    uint32_t weight;         /* fair-class relative weight */
    uint64_t vruntime;       /* fair-class virtual runtime */
    uint64_t runtime_ticks;  /* ticks charged while running, for stats */
    uint8_t policy;          /* NORMAL/FIFO/RR base policy */
    uint8_t rt_priority;     /* base RT priority 1..99 (0 for NORMAL) */
    uint8_t rt_slice;        /* RR remaining ticks */
    bool on_rq;              /* linked in its class queue on cpu.affinity */
    bool yield_requested;    /* sched_yield asked for a tail requeue */
    bool rt_requeue_head;    /* internal: current RT task requeue at head */
};

/* rt_mutex ownership/blocking graph. */
struct task_pi_state {
    struct rt_mutex *blocked_on; /* mutex this task waits on, if any */
    list_t held_locks;           /* rt_mutex.held_node list owned by task */
    uint8_t priority;            /* temporary inherited RT priority 0..99 */
    uint8_t waiter_prio;         /* priority published while rt_mutex-waiting */
    uint32_t waiting;            /* atomic mirror of blocked_on!=NULL */
};

/* Generic wait/sleep state. */
struct task_wait_state {
    struct wait_queue *queue;    /* owning wait queue, or NULL */
    uint32_t deadline_ticks;     /* absolute tick deadline when timed */
    bool timed;                  /* timeout is active */
};

/* High-resolution sleep deadline and latency-observation timestamps. */
struct task_timing_state {
    uint64_t wake_ns;             /* wake timestamp for observation */
    uint64_t hrtimer_deadline_ns; /* absolute hi-res deadline; 0 = none */
    uint64_t timer_irq_latency_ns; /* deadline -> timer ISR latency */
};

/* Queue membership links.  A task may have run/wait/sleep/hrtimer links
 * unlinked or linked according to its current blocking state; the switch and
 * wait-queue protocols decide which sets are valid. */
struct task_link_state {
    list_node_t run;       /* class run queue */
    list_node_t sleep;     /* CPU sleep queue (tick timeout) */
    list_node_t wait;      /* wait queue / mutex / rt_mutex wait list */
    list_node_t hrtimer;   /* CPU hrtimer queue (hi-res sleep) */
};

/*
 * Exit/join handshake.  task_exit() publishes exit.status then marks the task
 * DEAD.  exit.done is set only after sched_finish_switch() signs off the
 * switch-out, i.e. after the task has really left its stack; joiners wait for
 * that event before reusing the slot.  exit.claimed is owned by one joiner
 * and protected by the task pool lock.
 */
struct task_exit_state {
    int status;             /* exit code passed to task_exit() */
    bool done;              /* switch-out signed off; slot is fully off CPU */
    bool claimed;           /* a joiner owns this zombie until reaping */
};

struct task {
    uint64_t sp;             /* saved RSP; MUST stay at offset 0 */
    uintptr_t stack_low;     /* lowest address, holds the stack canary */
    uintptr_t stack_high;    /* one past the highest stack byte */
    enum task_state state;
    uint32_t preempt_count;  /* >0 disables passive preemption; per-task */

    struct task_cpu_state cpu;
    struct task_sched_state sched;
    struct task_pi_state pi;
    struct task_wait_state wait;
    struct task_timing_state timing;
    struct task_link_state links;
    struct task_exit_state exit;

    /* Identity and entry metadata. */
    void (*entry)(void *);   /* task entry; returning exits with status 0 */
    void *arg;
    uint32_t id;
    const char *name;
};

/* Effective RT classification used by the scheduler and rt_mutex. */
static inline bool task_sched_is_rt(const struct task *task)
{
    return task != NULL &&
           (task->sched.policy != TASK_SCHED_NORMAL ||
            task->pi.priority != 0U);
}

static inline uint8_t task_effective_rt_prio_with_pi(const struct task *task,
                                                    uint8_t pi_priority)
{
    uint8_t prio = 0U;

    if (task == NULL)
        return 0U;
    if (task->sched.policy != TASK_SCHED_NORMAL) {
        prio = task->sched.rt_priority;
        if (prio < SCHED_RT_PRIO_MIN)
            prio = SCHED_RT_PRIO_MIN;
        if (prio > SCHED_RT_PRIO_MAX)
            prio = SCHED_RT_PRIO_MAX;
    }
    if (pi_priority > prio)
        prio = pi_priority;
    return prio;
}

static inline uint8_t task_effective_rt_prio(const struct task *task)
{
    return task_effective_rt_prio_with_pi(
        task, task != NULL ? task->pi.priority : 0U);
}

/*
 * A base RR task remains round-robin unless inheritance actually raised its
 * effective priority above its base.  A NORMAL task with a pi boost is
 * effective-RT and behaves as FIFO; a base FIFO task is always FIFO.
 */
static inline bool task_rt_is_rr_effective(const struct task *task)
{
    return task != NULL && task->sched.policy == TASK_SCHED_RR &&
           task->pi.priority <= task->sched.rt_priority;
}

/*
 * CPU0's boot context.  Phase 2 uses it as the task that switches away from
 * the boot stack; phase 3 makes it CPU0's per-CPU idle task (current and
 * idle_task pointers).  Its stack_low/stack_high are the boot stack bounds.
 */
extern struct task task_boot;

/*
 * Initialize the boot/idle task descriptor.  Must be called before
 * sched_init(&task_boot) or any manual task_switch() that uses task_boot.
 */
void task_init_boot(void);

/*
 * Create a task from the static pool and prepare its initial stack frame.
 * Returns NULL when the pool is exhausted; a NULL entry is a programming
 * error and panics.  The new task starts in TASK_STATE_READY with its
 * links.run unlinked; the scheduler must enqueue it before it can run.
 * Pool allocation/reaping is serialized by a global lock; a slot held by an
 * unreaped DEAD task is not available to the allocator.
 */
struct task *task_create(void (*entry)(void *), void *arg, const char *name);

/*
 * Create a task pinned to cpu.  The CPU must be online and have a
 * scheduler when the task is eventually enqueued; creation itself only
 * initializes the descriptor.  task_create() pins to the calling CPU.
 * task_create_unpinned() creates a fair task that the scheduler may migrate
 * through wake placement / idle pull.  Enqueue still chooses the initial
 * CPU for an unpinned task.
 */
struct task *task_create_on(uint32_t cpu, void (*entry)(void *), void *arg,
                            const char *name);
struct task *task_create_unpinned(void (*entry)(void *), void *arg,
                                  const char *name);

/*
 * Create a pinned RT task with base policy TASK_SCHED_FIFO or TASK_SCHED_RR
 * and priority 1..99.  RT tasks are intentionally created pinned: phase 8
 * does not implement RT load balancing.  The scheduler's effective class is
 * decided by task_sched_is_rt()/task_effective_rt_prio().
 */
struct task *task_create_rt_on(uint32_t cpu, enum task_sched_policy policy,
                               uint8_t priority, void (*entry)(void *),
                               void *arg, const char *name);
struct task *task_create_rt(enum task_sched_policy policy, uint8_t priority,
                            void (*entry)(void *), void *arg,
                            const char *name);

/*
 * Initialize the static idle task used by an AP (cpu >= 1).  The AP calls
 * this before sched_init(); the idle task uses the supplied AP stack bounds
 * and is never placed on a run queue.  CPU0 uses task_boot instead.
 */
struct task *task_init_ap_idle(uint32_t cpu, uintptr_t stack_low,
                               uintptr_t stack_high);

/*
 * Terminate the current task with exit status.  Never returns.  The task
 * switches away in TASK_STATE_DEAD and remains a zombie until task_join()
 * reaps its slot.  Returning from a task entry is equivalent to
 * task_exit(0).
 *
 * The caller must be a normal RUNNING, non-idle task with IF enabled and
 * preempt_count == 0.  It must have released ordinary mutexes and wait
 * objects; spinlocks/irqsave sections are detected by the context checks and
 * a still-held rt_mutex is rejected.  No held-lock release is automatic.
 */
NORETURN void task_exit(int status);

/*
 * Wait for a task to exit and reclaim its static slot.  The target must be a
 * live (READY/RUNNING/BLOCKED) or zombie task from the static task pool, and
 * must not be the caller or an idle task.  The caller must be a normal RUNNING
 * task (task context); it blocks without a timeout while waiting.
 *
 * Only one joiner may claim a target.  On success the exit status is stored
 * in *status when non-NULL and the slot is returned to TASK_STATE_NEW; the
 * pointer is invalid after this call until a later task_create() returns the
 * same slot.  Returns false for an invalid/free/already-claimed target.  A
 * task that exits without a joiner remains a DEAD zombie and its slot is not
 * reused.
 */
bool task_join(struct task *task, int *status);

/*
 * Scheduler callback after a DEAD task's switch-out has been signed off by
 * the next task.  Sets task.exit.done under the join wait-queue lock and
 * wakes joiners.  The caller must not invoke this before the task has really
 * left the CPU (sched_finish_switch() is the sign-off point).
 */
void task_exit_ready(struct task *task);

/*
 * Change a fair task's CPU affinity / pin policy.
 *
 * cpu is either a concrete CPU id or CPU_AFFINITY_ANY:
 *   - CPU_AFFINITY_ANY unpins the task.  It is allowed on a RUNNING/on_cpu
 *     task because nothing moves immediately; if the task is READY and
 *     queued, idle CPUs are kicked to pull it.  A later wake/idle pull may
 *     move it.
 *   - A concrete CPU pins the task.  Re-pinning to its current CPU is
 *     allowed on a RUNNING/on_cpu task; migrating to a different CPU is not.
 *   - READY and already queued: claim both CPU rq_locks in ascending CPU
 *     order, dequeue from the source class queue and enqueue on target;
 *   - READY and not queued: update affinity; a later enqueue uses target;
 *   - BLOCKED and off-CPU: update affinity, move its active timeout from the
 *     source CPU sleepq to target, and rebase the absolute deadline into the
 *     target CPU's tick domain; the future wake runs on target.
 * Idle tasks, NEW/DEAD tasks, invalid CPU ids, offline CPUs and CPUs without
 * an initialized scheduler return false.  A READY/BLOCKED task whose context switch has not
 * been signed off yet (task.cpu.switching_out) also returns false rather than
 * racing the switch; this window is short and the caller may retry after the
 * task is fully off-CPU.  The caller must not hold an rq_lock.  This is a
 * pin-policy/READY/BLOCKED migration helper; migrating a currently running
 * task to another CPU still requires stop/remote coordination and is
 * deliberately not supported here.
 */
bool task_set_affinity(struct task *task, uint32_t cpu);

/*
 * Set a fair task's relative weight (SCHED_WEIGHT_MIN..SCHED_WEIGHT_MAX).
 * Weight only affects future tick accounting; the task is not requeued.
 * Returns false for non-fair, NEW/DEAD tasks or an offline/uninitialized
 * target CPU.
 * The caller must not hold an rq_lock.  Invalid weight values panic.
 */
bool task_set_weight(struct task *task, uint32_t weight);

/*
 * Low-level context switch used by the scheduler.
 *
 * The caller owns task states and run-queue membership; this function only
 * checks the pointer/IF preconditions and switches the saved RSP/registers.
 * Returns when another task switches back to prev.
 */
void task_switch_raw(struct task *prev, struct task *next);

/*
 * Manual state-checked context switch from prev to next.
 *
 * Contract:
 *   - interrupts must be disabled (IF=0);
 *   - prev must be TASK_STATE_RUNNING, next must be TASK_STATE_READY;
 *   - the call returns only after another task switches back to prev.
 *
 * Phase 3's scheduler uses task_switch_raw() instead.
 */
void task_switch(struct task *prev, struct task *next);

/* True when the 64-bit stack canary at stack_low is intact. */
bool task_check_canary(const struct task *task);

/*
 * Phase 6 blocking and sleep contract.
 *
 * task_assert_can_block() panics unless the current context is a normal
 * RUNNING task, not in IRQ context, with preempt_count == 0 and IF enabled.
 * Blocking primitives must call it at entry.
 */
void task_assert_can_block(const char *who);

/*
 * Prepare the current task to block while the caller's wait-queue/mutex
 * condition lock is held.  wait_list is the caller's waiter list (task
 * links.wait); wq is the owning wait_queue for generic waits, or NULL for a
 * mutex.  This sets state=BLOCKED, records optional timeout data and adds
 * the task to the local CPU's sleep queue when timed; the caller releases
 * its condition lock and then calls task_block().  Lock order is
 * condition-lock -> local rq_lock.
 */
void task_prepare_block(list_t *wait_list, struct wait_queue *wq, bool timed,
                        uint32_t deadline);

/*
 * Schedule the current task away.  The caller must have prepared the task
 * under the wait-queue / mutex lock: state == TASK_STATE_BLOCKED, and any
 * links.wait has been inserted.  This function only performs the scheduling
 * step after that lock has been dropped.  It returns when the task is woken.
 * If the task was already scheduled/woken before this call, it returns
 * without sleeping.  A wake recorded while the task is still on_cpu is stored
 * in cpu.wake_pending and is resolved by the scheduler.
 */
void task_block(void);

/*
 * Low-level wakeup of a BLOCKED task.  The caller must already have removed
 * any links.wait from its queue and updated the protected condition.  Safe
 * from task and IRQ context; never schedules.  A task whose cpu.on_cpu is
 * still set gets cpu.wake_pending and is handled by its own
 * task_block/scheduler path instead of being put on the run queue twice.
 */
void task_unblock(struct task *task);

/*
 * Sleep the current task for at least ticks timer ticks.  ticks == 0 returns
 * immediately.  Woken tasks return normally; callers that need to know why
 * they woke should use a wait queue and recheck their condition.
 */
void task_sleep_ticks(uint32_t ticks);

/*
 * High-resolution absolute sleep.  Blocks until time_now_ns() reaches
 * deadline_ns (must use the calibrated TSC/timebase; falls back to tick
 * sleep when the one-shot timer is unavailable).  Callers that need exact
 * timer IRQ latency can inspect task.timing.timer_irq_latency_ns after return.
 * While BLOCKED with an active hrtimer deadline, a task is not migrated;
 * the deadline lives on the current CPU's hrtimer queue.
 */
void task_sleep_until_ns(uint64_t deadline_ns);

/* Called once per timer tick on each CPU to expire that CPU's sleep queue. */
void task_sleep_tick(void);

#endif /* TASK_LAB_TASK_H */
