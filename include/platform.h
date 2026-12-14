#ifndef TASK_LAB_PLATFORM_H
#define TASK_LAB_PLATFORM_H

#include "types.h"

/*
 * Machine-level termination hooks.
 *
 * PLATFORM_EXIT_PASS/FAIL are values written to QEMU's isa-debug-exit
 * device.  QEMU turns value V into process exit status (V << 1) | 1.
 *
 * platform_exit() is the test harness's explicit termination path.  It is
 * not a real poweroff: it only exists on QEMU with the debug-exit device.
 * platform_halt() stops this CPU forever with interrupts disabled.
 */
#define PLATFORM_EXIT_PASS 0U
#define PLATFORM_EXIT_FAIL 1U

NORETURN void platform_exit(uint32_t status);
NORETURN void platform_halt(void);

#endif /* TASK_LAB_PLATFORM_H */
