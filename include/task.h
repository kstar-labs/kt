#ifndef TASK_LAB_TASK_H
#define TASK_LAB_TASK_H

#include "list.h"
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
 * sleep-timeout state.  A task owns a kernel stack and a saved stack pointer.
 * `sp` MUST be the first field: arch/x86_64/switch.S stores the outgoing
 * context at offset 0.  The switch itself saves/restores the x86_64
 * callee-saved GPRs (rbx, rbp, r12-r15) and RSP; it runs with IF=0, so the
 * caller must save/restore interrupt flags at its API boundary.  New tasks
 * start with IF enabled.  RFLAGS, FPU/SIMD and FS/GS are not switched.
 * There is still no task exit/join.
 */
struct wait_queue;

enum task_state {
    TASK_STATE_NEW = 0, /* free slot in the static pool / unstarted task */
    TASK_STATE_READY,   /* runnable; normally queued on the CPU run queue */
    TASK_STATE_RUNNING, /* currently on the CPU */
    TASK_STATE_BLOCKED  /* sleeping; not on the CPU and not on the run queue */
};

struct task {
    uint64_t sp;             /* saved RSP for the context switch */
    uintptr_t stack_low;     /* lowest address, holds the stack canary */
    uintptr_t stack_high;    /* one past the highest stack byte */
    enum task_state state;
    uint32_t preempt_count;  /* >0 disables passive preemption; per-task */
    bool on_cpu;             /* currently the CPU's current task */
    bool wake_pending;       /* woken while still on_cpu in BLOCKED state */
    list_node_t run_node;    /* membership in the current CPU run queue */
    list_node_t wait_node;   /* membership in a wait queue or mutex wait list */
    struct wait_queue *wait_queue; /* wait queue owning wait_node, if any */
    bool wait_timed;         /* wait_deadline is active */
    uint32_t wait_deadline;  /* absolute timer tick when wait_timed */
    void (*entry)(void *);   /* task entry; must not return */
    void *arg;
    uint32_t id;
    const char *name;
};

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
 * run_node unlinked; the scheduler must enqueue it before it can run.
 */
struct task *task_create(void (*entry)(void *), void *arg, const char *name);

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
 * Schedule the current task away.  The caller must have prepared the task
 * under the wait-queue / mutex lock: state == TASK_STATE_BLOCKED, and any
 * wait_node has been inserted.  This function only performs the scheduling
 * step after that lock has been dropped.  It returns when the task is woken.
 * If a wakeup/timer raced ahead of the schedule (state already RUNNING or
 * wake_pending set), it returns without sleeping.
 */
void task_block(void);

/*
 * Low-level wakeup of a BLOCKED task.  The caller must already have removed
 * any wait_node from its queue and updated the protected condition.  Safe
 * from task and IRQ context; never schedules.  A task still on_cpu is marked
 * wake_pending and is handled by its own task_block/scheduler path instead
 * of being put on the run queue twice.
 */
void task_unblock(struct task *task);

/*
 * Sleep the current task for at least ticks timer ticks.  ticks == 0 returns
 * immediately.  Woken tasks return normally; callers that need to know why
 * they woke should use a wait queue and recheck their condition.
 */
void task_sleep_ticks(uint32_t ticks);

/* Called once per timer tick (IRQ context) to expire wait/sleep deadlines. */
void task_sleep_tick(void);

#endif /* TASK_LAB_TASK_H */
