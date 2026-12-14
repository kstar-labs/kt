#ifndef TASK_LAB_PREEMPT_H
#define TASK_LAB_PREEMPT_H

#include "types.h"

/*
 * Phase 5 preemption control.
 *
 * preempt_count lives in struct task (not per-CPU): it must follow the task
 * across switches.  While count > 0, timer IRQs still occur but trap-return
 * preemption is suppressed.  When the count reaches zero, preempt_enable()
 * consumes a pending need_resched if IF is already enabled; when an irqsave
 * lock is released, IF is restored afterwards and the pending timer IRQ is
 * consumed by the trap-return hook instead.
 *
 * Before the scheduler has a current task (early boot), preempt_disable()
 * has no task to account against and is a no-op.
 */
void preempt_disable(void);
void preempt_enable(void);

/* True when the current CPU is not in IRQ context and the current task has
 * preempt_count == 0 (or no current task exists yet). */
bool preemptible(void);

#endif /* TASK_LAB_PREEMPT_H */
