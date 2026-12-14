#ifndef TASK_LAB_TASK_H
#define TASK_LAB_TASK_H

#include "types.h"

/*
 * Phase 2 task abstraction.
 *
 * Scope: manual two-task switching on the BSP (SMP=1).  There is no
 * scheduler, no run queue, no task exit, no timer and no preemption.
 *
 * A task owns a kernel stack and a saved stack pointer.  `sp` MUST be the
 * first field: arch/x86_64/switch.S stores the outgoing context at offset 0.
 * The context switch saves/restores the x86_64 callee-saved GPRs
 * (rbx, rbp, r12-r15) and RSP; callers must therefore run with interrupts
 * disabled and must not rely on caller-saved registers or RFLAGS being
 * switched by the context switch.
 */
enum task_state {
    TASK_STATE_NEW = 0, /* free slot in the static pool / unstarted task */
    TASK_STATE_READY,   /* created or switched out, can be resumed */
    TASK_STATE_RUNNING  /* currently on the CPU */
};

struct task {
    uint64_t sp;             /* saved RSP for the context switch */
    uintptr_t stack_low;     /* lowest address, holds the stack canary */
    uintptr_t stack_high;    /* one past the highest stack byte */
    enum task_state state;
    void (*entry)(void *);   /* task entry; must not return */
    void *arg;
    uint32_t id;
    const char *name;
};

/*
 * The BSP is represented by this task while a test switches away from its
 * boot stack.  Its stack_low/stack_high are the boot stack bounds.
 */
extern struct task task_boot;

/*
 * Initialize the boot task descriptor.  Must be called before the first
 * task_switch() that uses task_boot.
 */
void task_init_boot(void);

/*
 * Create a task from the static pool and prepare its initial stack frame.
 * Returns NULL when the pool is exhausted; a NULL entry is a programming
 * error and panics.  The new task starts in TASK_STATE_READY.
 */
struct task *task_create(void (*entry)(void *), void *arg, const char *name);

/*
 * Manual context switch from prev to next.
 *
 * Contract:
 *   - interrupts must be disabled (IF=0);
 *   - prev must be TASK_STATE_RUNNING, next must be TASK_STATE_READY;
 *   - the call returns only after another task switches back to prev.
 */
void task_switch(struct task *prev, struct task *next);

/* True when the 64-bit stack canary at stack_low is intact. */
bool task_check_canary(const struct task *task);

#endif /* TASK_LAB_TASK_H */
