#ifndef TASK_LAB_SCHED_H
#define TASK_LAB_SCHED_H

#include "types.h"

struct task;

/*
 * Phase 3 cooperative scheduler (single CPU; SMP=1).
 *
 * Contract:
 *   - scheduler state is per-CPU: current, idle_task and the FIFO run queue
 *     are all read through this_cpu();
 *   - all scheduler operations require interrupts disabled (IF=0);
 *   - the idle task is never placed on the run queue;
 *   - RUNNING tasks are not queued; queued tasks are linked through
 *     task.run_node in the per-CPU FIFO list;
 *   - no timer/preemption, no task exit, no blocking, no wait queues.
 *
 * The scheduler is initialized with the task that is already running on
 * this CPU.  In phase 3 that is CPU0's boot task, which becomes the per-CPU
 * idle task and runs the boot-stack idle loop after boot.
 */

/*
 * Initialize this CPU's scheduler.  idle_task must be the currently running
 * task, must be TASK_STATE_RUNNING and must not be on a run queue.  It
 * becomes both current and idle_task.  The run queue starts empty.
 */
void sched_init(struct task *idle_task);

struct task *sched_current(void);

/*
 * Append a READY, not-yet-queued, non-idle task to this CPU's run queue.
 */
void sched_enqueue(struct task *task);

/*
 * Cooperative yield: requeue the current task (unless it is idle), pick the
 * next FIFO READY task (or idle when the queue is empty), and switch.
 * If the current task is the only runnable task, no switch happens.
 */
void sched_yield(void);

/*
 * Core scheduling point.  In phase 3 the current task must be RUNNING; if it
 * is not idle it is requeued before the next task is picked.  Future
 * blocking/exit paths will extend this contract.  Must run with IF=0.
 */
void sched_schedule(void);

#endif /* TASK_LAB_SCHED_H */
