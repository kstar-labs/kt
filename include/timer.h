#ifndef TASK_LAB_TIMER_H
#define TASK_LAB_TIMER_H

#include "types.h"

/*
 * Phase 4 timer policy.  The LAPIC timer is calibrated and started in
 * periodic mode at TIMER_TICK_HZ.  Phase 6 extends the tick handler to
 * expire wait/sleep deadlines; it still never calls the scheduler.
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
 * Start the BSP timer.  The caller must have an initialized scheduler on
 * this CPU and interrupts disabled; the timer interrupt is unmasked while
 * IF remains 0 until a task or the idle loop enables interrupts.
 */
void timer_start(void);

#endif /* TASK_LAB_TIMER_H */
