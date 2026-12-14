#ifndef TASK_LAB_SCHED_CLASS_H
#define TASK_LAB_SCHED_CLASS_H

#include "types.h"

struct cpu;
struct task;

/*
 * Scheduler classes (phase 7a).
 *
 * A class owns the run-queue organization and the scheduling policy for
 * tasks assigned to it.  The hooks are called with the target CPU's
 * rq_lock held; enqueue/dequeue/pick_next run with interrupts disabled at
 * the caller's boundary, and tick runs from timer IRQ context.  Hooks must
 * not sleep, block, schedule, or acquire another lock.  The scheduler
 * selects classes in the priority order declared in sched.c; a class that
 * has no runnable task returns NULL from pick_next().
 *
 * tick() returns true when this tick should lead to a reschedule decision
 * (e.g. fair accounting, or an RR slice expiring).  FIFO RT and idle-only
 * ticks may return false so the timer ISR does not force a switch.
 */
struct sched_class {
    const char *name;
    void (*enqueue)(struct cpu *cpu, struct task *task);
    void (*dequeue)(struct cpu *cpu, struct task *task);
    struct task *(*pick_next)(struct cpu *cpu);
    bool (*tick)(struct cpu *cpu, struct task *task);
};

/*
 * Higher-priority classes are tried first; idle is the final fallback.
 * Phase 8 adds RT ahead of fair; fair is the NORMAL policy.
 */
extern const struct sched_class sched_class_rt;
extern const struct sched_class sched_class_fair;
extern const struct sched_class sched_class_idle;

/*
 * Relative fair weights.  There is deliberately no nice-value mapping yet:
 * 1024 is the default and is the vruntime accounting base.  A task with
 * weight 2048 receives twice the CPU share of a 1024-weight task.
 */
#define SCHED_WEIGHT_DEFAULT 1024U
#define SCHED_WEIGHT_MIN     1U
#define SCHED_WEIGHT_MAX     1048576U

#endif /* TASK_LAB_SCHED_CLASS_H */
