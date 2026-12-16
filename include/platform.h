#ifndef TASK_LAB_PLATFORM_H
#define TASK_LAB_PLATFORM_H

#include "kt/types.h"

/*
 * 机器级终止钩子。
 *
 * PLATFORM_EXIT_PASS/FAIL 是写入 QEMU isa-debug-exit 设备的值。
 * QEMU 把值 V 转换成进程退出状态 (V << 1) | 1。
 *
 * platform_exit() 是测试框架的显式终止路径。它不是真正的关机：
 * 只在带 debug-exit 设备的 QEMU 上存在。platform_halt() 在关中断
 * 状态下让当前 CPU 永久停机。
 */
#define PLATFORM_EXIT_PASS 0U
#define PLATFORM_EXIT_FAIL 1U

KT_NORETURN void platform_exit(uint32_t status);
KT_NORETURN void platform_halt(void);

#endif /* TASK_LAB_PLATFORM_H */
