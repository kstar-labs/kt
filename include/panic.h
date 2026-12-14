#ifndef TASK_LAB_PANIC_H
#define TASK_LAB_PANIC_H

#include "types.h"

/*
 * Prints "PANIC: ..." and terminates the machine through the QEMU test exit
 * device.  It must never return.  Calling it with interrupts enabled or
 * inside an IRQ handler is a bug in the caller: there is no unwinding.
 */
NORETURN void panic(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif /* TASK_LAB_PANIC_H */
