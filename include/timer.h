#ifndef TASK_LAB_TIMER_H
#define TASK_LAB_TIMER_H

#include "types.h"

/*
 * Phase 4 timer policy.  The LAPIC timer is calibrated and started in
 * periodic mode at TIMER_TICK_HZ; the trap handler itself only accounts the
 * tick and sets need_resched.
 */
#define TIMER_TICK_HZ 1000U

/*
 * Start the BSP timer.  The caller must have an initialized scheduler on
 * this CPU and interrupts disabled; the timer interrupt is unmasked while
 * IF remains 0 until a task or the idle loop enables interrupts.
 */
void timer_start(void);

#endif /* TASK_LAB_TIMER_H */
