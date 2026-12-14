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
 * preempt.h/spinlock.h).  A task owns a kernel stack and a saved stack
 * pointer.  `sp` MUST be the first field: arch/x86_64/switch.S stores
 * the outgoing context at offset 0.  The switch itself saves/restores the
 * x86_64 callee-saved GPRs (rbx, rbp, r12-r15) and RSP; it runs with IF=0,
 * so the caller must save/restore interrupt flags at its API boundary.  New
 * tasks start with IF enabled.  RFLAGS, FPU/SIMD and FS/GS are not switched.
 * There is still no task exit/join/block.
 */
enum task_state {
    TASK_STATE_NEW = 0, /* free slot in the static pool / unstarted task */
    TASK_STATE_READY,   /* runnable; normally queued on the CPU run queue */
    TASK_STATE_RUNNING  /* currently on the CPU */
};

struct task {
    uint64_t sp;             /* saved RSP for the context switch */
    uintptr_t stack_low;     /* lowest address, holds the stack canary */
    uintptr_t stack_high;    /* one past the highest stack byte */
    enum task_state state;
    uint32_t preempt_count;  /* >0 disables passive preemption; per-task */
    list_node_t run_node;    /* membership in the current CPU run queue */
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

#endif /* TASK_LAB_TASK_H */
