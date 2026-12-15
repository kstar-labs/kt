#ifndef TASK_LAB_ARG_H
#define TASK_LAB_ARG_H

/*
 * -nostdinc 下无法使用 <stdarg.h>。这些是编译器的内建接口，真正的
 * stdarg.h 包装的也正是它们。
 */
typedef __builtin_va_list va_list;

#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_end(ap)         __builtin_va_end(ap)
#define va_arg(ap, type)   __builtin_va_arg(ap, type)
#define va_copy(dst, src)  __builtin_va_copy(dst, src)

#endif /* TASK_LAB_ARG_H */
