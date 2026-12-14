#ifndef TASK_LAB_LATENCY_H
#define TASK_LAB_LATENCY_H

#include "types.h"

struct task;

/*
 * Always-on, low-cost scheduling/timer latency observations (phase 8a).
 *
 * - wake->run: sched_wake_locked() stamps task.timing.wake_ns; the scheduler
 *   settles it when the task is selected.
 * - tick_gap: TSC interval between real 1 kHz timer ticks.
 * - timer_irq: deadline -> timer ISR entry for expired high-res sleepers.
 * - switches: context switches performed by sched_schedule().
 *
 * The counters live in struct cpu and are updated only by the local CPU.
 * They are diagnostics, not a hard real-time guarantee.
 */
struct latency_stats {
    uint64_t wake_count;
    uint64_t wake_min_ns;
    uint64_t wake_max_ns;
    uint64_t wake_sum_ns;
    uint64_t wake_last_ns;

    uint64_t tick_count;
    uint64_t tick_gap_min_ns;
    uint64_t tick_gap_max_ns;
    uint64_t tick_gap_sum_ns;
    uint64_t tick_gap_last_ns;
    uint64_t last_tick_ns;

    uint64_t timer_irq_count;
    uint64_t timer_irq_min_ns;
    uint64_t timer_irq_max_ns;
    uint64_t timer_irq_sum_ns;
    uint64_t timer_irq_last_ns;

    uint64_t switches;
};

void latency_reset_current(void);
const struct latency_stats *latency_current_stats(void);

/* Stamp/complete a task's wake->run measurement. */
void latency_mark_wake(struct task *task);
void latency_mark_run(struct task *task, uint64_t now_ns);

/* Timer-side observations. */
void latency_tick(uint64_t now_ns);
void latency_timer_irq(uint64_t latency_ns);
void latency_switch(void);

#endif /* TASK_LAB_LATENCY_H */
