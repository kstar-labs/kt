#ifndef TASK_LAB_TIMER_H
#define TASK_LAB_TIMER_H

#include "types.h"

/*
 * Periodic per-CPU tick policy at TIMER_TICK_HZ.  The BSP calibrates the
 * LAPIC timer once before AP bringup; every CPU then starts its own timer
 * with the calibrated ticks/interrupt.  The tick handler expires local
 * sleep-queue deadlines, calls sched_tick() for class accounting, and sets
 * need_resched, but never calls the scheduler.
 */
#define TIMER_TICK_HZ 1000U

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

#endif /* TASK_LAB_TIMER_H */
