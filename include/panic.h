#ifndef TASK_LAB_PANIC_H
#define TASK_LAB_PANIC_H

#include "kt/types.h"

/*
 * 打印 "PANIC: ..." 并通过 QEMU 测试退出设备终止机器。它绝不能返回。
 * 在开中断时或 IRQ 处理程序内部调用它属于调用方的 bug：这里没有
 * 栈展开。
 */
KT_NORETURN void panic(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif /* TASK_LAB_PANIC_H */
