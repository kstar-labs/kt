#ifndef TASK_LAB_CONSOLE_H
#define TASK_LAB_CONSOLE_H

#include "arg.h"
#include "kt/types.h"

/*
 * console 输出发往 COM1（QEMU -serial）。
 *
 * 格式支持有意保持精简：
 *   %%  %c  %s  %d  %u  %x  %p
 * 整数转换接受长度修饰符 l、ll 和 z。
 * 不支持宽度、精度和标志；使用它们就是 bug。
 *
 * 输出是同步的（在 UART 上忙等）。公共输出函数在一次调用期间持有
 * 内部的全局 irqsave spinlock（本地关 IF 加 kt_preempt_disable），因此
 * 定时器无法在消息输出到一半时抢占任务。该锁不可重入：中断处理
 * 程序不得打印，调用方也不得在一个公共 console 函数内部嵌套另一个。
 * 第一次公共输出之前必须先初始化 per-CPU GS（锁的抢占计数会用到
 * this_cpu()）。
 */
void console_init(void);
void console_putc(char c);
void console_write(const char *s);

void console_vprintf(const char *fmt, va_list ap) __attribute__((format(printf, 1, 0)));
void console_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif /* TASK_LAB_CONSOLE_H */
