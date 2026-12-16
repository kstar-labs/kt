#ifndef TASK_LAB_CPU_H
#define TASK_LAB_CPU_H

#include "kernel_cpu.h"

#include "arch.h"

#if ARCH_X86_64
#include "arch/x86_64/cpu.h"
#else
#error "Unsupported architecture"
#endif

/*
 * 宿主内核的 CPU bring-up 和 idle 接口。
 *
 * 调度器核心只依赖 kernel_cpu.h 的每 CPU 状态和 kernel_port.h 的 port 接口；
 * 本头文件把 x86_64 参考宿主的每 CPU 寻址（this_cpu()/GS）和启动辅助函数
 * 提供给宿主代码与测试。
 */

/* 为调用 CPU 建立基于 GS 的每 CPU 寻址。 */
void cpu_init_local(uint32_t cpu_index);

/* IDT 加载完成后完成 BSP 初始化（LAPIC、APIC ID、online 标志）。 */
void cpu_init_bsp(void);

/*
 * 选择 AP 是否初始化调度器 + idle 任务 + LAPIC 定时器。该标志必须在
 * smp_start_secondaries() 之前设置。单核自测保持禁用，使 AP 沿用阶段 1a 的
 * 直接 idle 循环。
 */
void smp_set_ap_scheduler(bool enable);

/* 启动 cpus[1..CONFIG_SMP_CPUS-1] 并等待每个 CPU 报告 online。 */
void smp_start_secondaries(void);

/* AP 的 C 入口，由低地址 trampoline 以 AP 索引调用。 */
NORETURN void cpu_ap_entry(uint32_t cpu_index);

/* 永不返回：开启中断并在每 CPU idle 循环中等待。 */
NORETURN void cpu_idle_loop(void);

#endif /* TASK_LAB_CPU_H */
