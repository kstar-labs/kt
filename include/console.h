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
 * Output is synchronous (busy-wait on the UART).  This interface is not
 * serialized: callers must ensure only one execution context prints at a
 * time.  The boot handshake already serializes AP bring-up output; phase 2
 * tests print only from the BSP.
 */
void console_init(void);
void console_putc(char c);
void console_write(const char *s);

void console_vprintf(const char *fmt, va_list ap) __attribute__((format(printf, 1, 0)));
void console_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif /* TASK_LAB_CONSOLE_H */
