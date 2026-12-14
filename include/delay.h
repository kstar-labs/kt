#ifndef TASK_LAB_DELAY_H
#define TASK_LAB_DELAY_H

#include "types.h"

/*
 * Busy-wait boot delays.  These are not the timer interrupt subsystem:
 * phase 1a only needs the INIT-SIPI spacing and timeout polling.  The BSP
 * drives the PIT directly; APs must not call these functions.
 */
void arch_delay_us(uint32_t us);
void arch_delay_ms(uint32_t ms);

#endif /* TASK_LAB_DELAY_H */
