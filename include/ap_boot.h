#ifndef TASK_LAB_AP_BOOT_H
#define TASK_LAB_AP_BOOT_H

#include "kt/types.h"

/*
 * 架构层提供的 AP 引导流程：
 *   arch_ap_prepare()               将 trampoline 复制到低端内存
 *   arch_ap_start(index, stack_top) 写入 mailbox 并发送 INIT/SIPI
 *
 * 调用方（BSP）负责等待 kt_cpus[index].online 变为 true 后，再启动下一个 AP。
 */
void arch_ap_prepare(void);
void arch_ap_start(uint32_t cpu_index, uintptr_t stack_top);

#endif /* TASK_LAB_AP_BOOT_H */
