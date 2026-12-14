#ifndef TASK_LAB_CONSOLE_H
#define TASK_LAB_CONSOLE_H

#include "arg.h"
#include "types.h"

/*
 * Console output goes to COM1 (QEMU -serial).
 *
 * Format support is deliberately small:
 *   %%  %c  %s  %d  %u  %x  %p
 * Integer conversions accept the length modifiers l, ll and z.
 * Width, precision and flags are not implemented; using them is a bug.
 *
 * Output is synchronous (busy-wait on the UART).  Public output functions
 * take an internal global irqsave spinlock (local IF disable plus
 * preempt_disable) for the duration of one call, so a timer cannot preempt a
 * task in the middle of a message.  The lock is not reentrant: interrupt
 * handlers must not print, and callers must not nest one public console
 * function inside another.  Per-CPU GS must be initialized before the first
 * public output (the lock's preempt accounting uses this_cpu()).
 */
void console_init(void);
void console_putc(char c);
void console_write(const char *s);

void console_vprintf(const char *fmt, va_list ap) __attribute__((format(printf, 1, 0)));
void console_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif /* TASK_LAB_CONSOLE_H */
