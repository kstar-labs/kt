#ifndef TASK_LAB_HRTIMER_H
#define TASK_LAB_HRTIMER_H

#include "types.h"

struct cpu;
struct task;

/*
 * High-resolution sleep/event support for the TSC-deadline LAPIC timer.
 *
 * A task that calls task_sleep_until_ns() is linked on cpu.hrtimerq while
 * BLOCKED; the local timer ISR expires due deadlines under rq_lock and wakes
 * them.  The queue is independent of the tick-timeout sleepq.  An armed
 * high-res sleep task is not migrated until it is woken (its deadline lives
 * in the source CPU's queue), which matches the pinned execution model used
 * by the cyclictest-style measurements.
 */
uint64_t hrtimer_next_deadline_ns_locked(struct cpu *cpu);
bool hrtimer_expire_locked(struct cpu *cpu, uint64_t isr_now_ns);
void hrtimer_cancel_locked(struct cpu *cpu, struct task *task);
bool hrtimer_available(void);

#endif /* TASK_LAB_HRTIMER_H */
