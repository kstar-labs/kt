#ifndef TASK_LAB_ARG_H
#define TASK_LAB_ARG_H

/*
 * <stdarg.h> is unavailable under -nostdinc.  These are the compiler's
 * builtins, which is exactly what the real stdarg.h wraps.
 */
typedef __builtin_va_list va_list;

#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_end(ap)         __builtin_va_end(ap)
#define va_arg(ap, type)   __builtin_va_arg(ap, type)
#define va_copy(dst, src)  __builtin_va_copy(dst, src)

#endif /* TASK_LAB_ARG_H */
