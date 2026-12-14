#ifndef TASK_LAB_TIMER_H
#define TASK_LAB_TIMER_H

#include "types.h"

/*
 * Per-CPU tick policy at TIMER_TICK_HZ (periodic, or a 1kHz tick inside the
 * TSC-deadline one-shot timer).  The BSP calibrates the LAPIC timer once
 * before AP bringup; every CPU then starts its own timer.  The tick handler
 * expires local sleep-queue deadlines, calls sched_tick() for class
 * accounting, and sets need_resched only when that class hook reports a
 * reschedule (or another event did), but never calls the scheduler.
 */
#define TIMER_TICK_HZ 1000U
#define TIMER_TICK_PERIOD_NS (1000000000ULL / TIMER_TICK_HZ)

/*
 * Wrap-safe comparison for absolute timer_ticks deadlines.
 * Returns true once now has reached/passed deadline.
 */
static inline bool timer_tick_reached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

/*
 * Start this CPU's timer after the BSP calibration.  The caller must have
 * initialized this CPU's scheduler and disabled interrupts; the timer LVT
 * is unmasked while IF remains 0 until a task or the idle loop enables it.
 */
void timer_start(void);

/*
 * Timer ISR entry (called by trap_handle with IF=0).  In TSC-deadline
 * one-shot mode it distinguishes a due 1kHz tick from an earlier high-res
 * deadline, runs tick accounting only for real ticks, expires hrtimer
 * sleepers and reprograms the next event.  In periodic fallback every timer
 * interrupt is a tick.  It never schedules.
 */
void timer_interrupt(void);

/* 1 when this CPU is using the TSC-deadline one-shot mode. */
bool timer_oneshot_enabled(void);

/*
 * Recompute min(next tick, earliest hrtimer) and program this CPU's timer.
 * Requires the local cpu->rq_lock held with IF=0 (or an equivalent local
 * critical section) because it reads cpu->hrtimerq.
 */
void timer_rearm_locked(void);

#endif /* TASK_LAB_TIMER_H */
