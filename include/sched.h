#ifndef TASK_LAB_SCHED_H
#define TASK_LAB_SCHED_H

#include "types.h"

struct task;
struct cpu;

/*
 * Phase 3 cooperative scheduler, extended in phase 5 with per-task
 * preempt_count, phase 6 with BLOCKED/sleep state, the SMP bridge with
 * per-CPU run-queue locks/affinity/cross-CPU wakeups, phase 7a with
 * replaceable scheduler classes and the fair class (weight + vruntime), and
 * phase 7c with unpinned fair-task placement/idle-pull migration.
 *
 * Contract:
 *   - scheduler state is per-CPU: current, idle_task, the class run queues
 *     and the tick-timeout sleep queue are read through this_cpu(); each
 *     CPU's rq_lock protects its run queues, current/idle and task state
 *     transitions owned by that CPU;
 *   - sched_init() requires IF=0; sched_schedule() saves/restores flags
 *     itself and releases the rq_lock before the actual context switch;
 *   - every task has a current task.cpu.affinity; new tasks default to the
 *     calling CPU, and task_set_affinity() can move a READY or BLOCKED task;
 *     sched_enqueue() enqueues on that CPU's run queue and wakes an idle
 *     target with a reschedule IPI;
 *   - each task belongs to `sched.class`; sched.c selects classes in the
 *     priority order declared there (phase 8: RT, fair, idle) and never
 *     hardcodes fair policy.  The idle task is never placed on a run queue;
 *   - RUNNING tasks are not queued; queued tasks are linked through
 *     task.links.run in their class's per-CPU queue and have task.sched.on_rq set;
 *     BLOCKED tasks are not on the CPU and not on a run queue;
 *   - a task has cpu.on_cpu set while it is the current task.  If a BLOCKED current
 *     task is woken before it actually switches out, the wake is recorded
 *     as cpu.wake_pending and resolved by task_block()/sched_schedule();
 *   - sched_enqueue() requires READY and !cpu.on_cpu; the idle task is never
 *     queued;
 *   - sched_schedule() saves/restores interrupt flags and rejects calls from
 *     IRQ context or from a task with preempt_count != 0; the timer/tick and
 *     reschedule IPI paths only account events and may set need_resched
 *     (tick sets it only when the class tick hook asks), and the trap-return
 *     hook consumes it when preemptible;
 *   - preempt_enable() may consume a pending need_resched after preempt_count
 *     reaches zero (with IF enabled); the trap-return hook does the same for
 *     normal timer ticks;
 *   - task lifecycle: a task may return from its entry or call task_exit();
 *     it becomes TASK_STATE_DEAD, is never requeued, and is not reclaimable
 *     until the next task's sched_finish_switch() signs off its switch-out
 *     and task_exit_ready() publishes exit.done.  task_join() waits for that
 *     point before reusing the fixed stack/slot.  Pinned fair tasks never
 *     move.  Unpinned fair tasks may be placed on the least-loaded CPU at
 *     enqueue/wake, migrated by task_set_affinity(), or pulled by an idle
 *     CPU.  Running tasks are never migrated; only READY or BLOCKED-off-CPU
 *     tasks are movable.
 *   - two-CPU run-queue operations (affinity migration, unpinned wake
 *     placement, idle pull) acquire rq_locks in ascending CPU index order.
 *
 * The scheduler is initialized with the task that is already running on
 * this CPU.  On CPU0 that is the boot task (boot stack); on APs the SMP
 * bridge initializes a static per-AP idle task using the AP stack.  The idle
 * task is never queued.
 */

/*
 * Initialize this CPU's scheduler.  idle_task must be the currently running
 * task, must be TASK_STATE_RUNNING and must not be on a run queue.  It
 * becomes both current and idle_task.  The run and sleep queues start
 * empty and the CPU's rq_lock is initialized here.
 */
void sched_init(struct task *idle_task);

struct task *sched_current(void);

/*
 * Enqueue a READY, not-yet-queued, non-idle task.  A pinned task goes to its
 * current affinity CPU; an unpinned fair task chooses the least-loaded online
 * CPU and updates task.cpu.affinity to it.  Takes the target rq_lock, sets
 * need_resched and sends a reschedule IPI if the target is another online
 * CPU.  The caller may hold IF either way; the function saves/restores it.
 */
void sched_enqueue(struct task *task);

/*
 * Low-level cross-CPU wakeup of a BLOCKED task.  Pinned tasks, tasks whose
 * cpu.on_cpu is still set or that are switching out, and the local waker path wake on the current
 * affinity CPU.  An unpinned off-CPU task chooses the least-loaded CPU,
 * drops any active timeout (it is being woken now), updates cpu.affinity and
 * enqueues there.  The target rq_lock protects sleep-queue removal, READY
 * state, class enqueue and need_resched; a remote target gets a reschedule
 * IPI.  The caller must already have removed links.wait and updated the wait
 * condition.  Never schedules.
 */
void sched_unblock(struct task *task);

/* As above but the target CPU's rq_lock is already held by the caller. */
bool sched_wake_locked(struct cpu *cpu, struct task *task);

/*
 * Cooperative yield: re-enqueue the current task into its class (unless it
 * is idle), ask classes for the next task (idle is the final fallback), and
 * switch.  If the current task is the only runnable task, no switch happens.
 */
void sched_yield(void);

/*
 * Idle-pull entry called by cpu_idle_loop() before halting.  If a fair task
 * is already queued locally it returns true so the idle loop schedules.
 * Otherwise it scans online CPUs for a READY unpinned fair task on a CPU
 * with at least two runnable fair tasks, moves one to this idle CPU while
 * holding both rq_locks in ascending CPU order, sets local need_resched and
 * returns true.  Running tasks and pinned tasks are never moved.  It never
 * schedules itself and requires an initialized scheduler for this CPU.
 */
bool sched_balance_idle(void);

/*
 * Change a task's temporary rt_mutex inheritance priority (0 clears it).
 * Effective RT priority is max(sched.rt_priority, pi.priority); a NORMAL task
 * with a nonzero pi.priority becomes an effective RT FIFO task.  If the task
 * is READY/queued it is dequeued and re-enqueued in the new class/priority;
 * a running task changes class/priority in place.  A higher-priority READY
 * task wakes the target CPU through a reschedule IPI when necessary.
 * Caller must not hold an rq_lock (rt_mutex holds its global PI lock).
 */
void sched_set_pi_boost(struct task *task, uint8_t priority);

/*
 * Called by the first code that runs after a context switch (task_bootstrap
 * for a new task, or the post-switch path in sched_schedule for an existing
 * task).  It signs off the previous task's cpu.switching_out window under the
 * local rq_lock, after which READY migration/idle pull may move that task.
 * If the previous task was DEAD, it then calls task_exit_ready() so joiners
 * learn that the stack/slot is fully off CPU.  Must run with interrupts
 * disabled.  A no-op when no switch is pending.
 */
void sched_finish_switch(void);

/*
 * Timer-tick accounting entry for the current CPU.  Runs in timer IRQ
 * context, calls the current task's sched.class->tick hook under the local
 * rq_lock (fair advances sched.vruntime/sched.runtime_ticks; RR consumes
 * sched.rt_slice), and
 * never schedules.  Returns true when the class wants the timer ISR to raise
 * need_resched; a FIFO RT tick returns false.  The timer ISR and trap-return
 * path still own need_resched/scheduling.
 */
bool sched_tick(void);

/*
 * Core scheduling point for the current CPU.  It may be called with IF
 * disabled or enabled; it saves flags, takes the CPU's rq_lock for the
 * decision, releases it before task_switch_raw(), clears need_resched and
 * restores flags when this task resumes.  It must not be called from IRQ
 * context or while current->preempt_count != 0.  The current task may be
 * RUNNING (normal yield/preemption), BLOCKED (task_block()), or DEAD
 * (task_exit()); a RUNNING
 * non-idle task is requeued and a BLOCKED one stays asleep unless
 * cpu.wake_pending records a wakeup that raced the switch.  A DEAD task is
 * never requeued and its switch-out is signed off by the next task.  A task
 * selected from the run queue has RUNNING and cpu.on_cpu published under the
 * same rq_lock before the lock is dropped.
 */
void sched_schedule(void);

#endif /* TASK_LAB_SCHED_H */
