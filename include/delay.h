#ifndef TASK_LAB_DELAY_H
#define TASK_LAB_DELAY_H

#include "types.h"

/*
 * Busy-wait boot delays.  These are not the timer interrupt subsystem:
 * startup needs INIT-SIPI spacing and LAPIC calibration needs a short wait.
 * The implementation uses the TSC once the timebase is calibrated and falls
 * back to PIT channel 2 before that.  The PIT fallback drives the PIT
 * directly, so APs must not call these functions.
 */
void arch_delay_us(uint32_t us);
void arch_delay_ms(uint32_t ms);

#endif /* TASK_LAB_DELAY_H */
