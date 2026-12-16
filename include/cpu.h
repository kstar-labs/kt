#ifndef TASK_LAB_CPU_H
#define TASK_LAB_CPU_H

#include "kernel_cpu.h"

#include "arch.h"
#include "latency.h"

#if ARCH_X86_64
#include "arch/x86_64/cpu.h"
#else
#error "Unsupported architecture"
#endif

/*
 * task-lab 参考宿主的每 CPU 状态。
 *
 * 这些字段不属于可移植的任务运行时：APIC ID、trap/IRQ 嵌套、tick/one-shot
 * 定时器硬件、诊断计数和 latency 统计由宿主内核拥有。运行时只通过
 * port_* 接口观察 IRQ 上下文、发送 IPI 等。
 */
struct host_cpu {
    uint32_t apic_id;
    uint32_t self_ok;
    uint32_t ipi_count;
    uint32_t spurious_count;
    uint32_t idle_count;
    uint32_t breakpoint_count;
    uint32_t irq_depth;
    uint32_t trap_sched_count;
    uint32_t resched_ipi_count;
    uint64_t timer_next_tick_ns;
    uint64_t timer_armed_deadline_ns;
    uint32_t timer_oneshot;
    struct latency_stats latency;
};

extern struct host_cpu host_cpus[MAX_CPUS];

/* 当前 CPU 的宿主状态；以运行时每 CPU 索引定位。 */
static inline struct host_cpu *host_this_cpu(void)
{
    return &host_cpus[this_cpu()->cpu_index];
}

/* 给定运行时 CPU 对象对应的宿主状态。 */
static inline struct host_cpu *host_cpu_of(const struct cpu *cpu)
{
    return &host_cpus[cpu->cpu_index];
}

/*
 * 宿主内核的 CPU bring-up 和 idle 接口。
 *
 * 调度器核心只依赖 kernel_cpu.h 的每 CPU 状态和 kernel_port.h 的 port 接口；
 * 本头文件把 x86_64 参考宿主的每 CPU 寻址（this_cpu()/GS）、宿主每 CPU 状态和
 * 启动辅助函数提供给宿主代码与测试。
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
