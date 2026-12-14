#ifndef TASK_LAB_SCHED_H
#define TASK_LAB_SCHED_H

#include "types.h"

struct task;

/*
 * Phase 3 cooperative scheduler (single CPU; SMP=1), extended in phase 5
 * with per-task preempt_count enforcement and in phase 6 with BLOCKED tasks
 * and sleep/wakeup state.
 *
 * Contract:
 *   - scheduler state is per-CPU: current, idle_task and the FIFO run queue
 *     are all read through this_cpu();
 *   - sched_init() and sched_enqueue() require IF=0; sched_schedule() saves
 *     and restores flags itself;
 *   - the idle task is never placed on the run queue;
 *   - RUNNING tasks are not queued; queued tasks are linked through
 *     task.run_node in the per-CPU FIFO list; BLOCKED tasks are not on the
 *     CPU and not on the run queue;
 *   - a task is on_cpu while it is the current task.  If a BLOCKED current
 *     task is woken before it actually switches out, the wake is recorded
 *     as wake_pending and resolved by task_block()/sched_schedule();
 *   - sched_enqueue() requires READY and !on_cpu; the idle task is never
 *     queued;
 *   - sched_schedule() saves/restores interrupt flags and rejects calls from
 *     IRQ context or from a task with preempt_count != 0; the timer ISR only
 *     accounts ticks/sleep timeouts and sets need_resched, and the trap-return
 *     hook consumes it when preemptible;
 *   - preempt_enable() may consume a pending need_resched after preempt_count
 *     reaches zero (with IF enabled); the trap-return hook does the same for
 *     normal timer ticks;
 *   - no task exit/join yet; blocking, wait queues and mutex are phase 6.
 *
 * The scheduler is initialized with the task that is already running on
 * this CPU.  In phases 3-6 that is CPU0's boot task, which becomes the
 * per-CPU idle task and runs the boot-stack idle loop after boot.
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
 * Core scheduling point.  It may be called with IF disabled or enabled; it
 * saves flags, disables interrupts for the decision/switch, clears
 * need_resched and restores flags when this task resumes.  It must not be
 * called from IRQ context or while current->preempt_count != 0.  The current
 * task may be RUNNING (normal yield/preemption) or BLOCKED (the task_block()
 * path); a RUNNING non-idle task is requeued, a BLOCKED one stays asleep
 * unless its wake_pending flag records a wakeup that raced the switch.
 */
void sched_schedule(void);

#endif /* TASK_LAB_SCHED_H */
