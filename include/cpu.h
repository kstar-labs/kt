#ifndef TASK_LAB_CPU_H
#define TASK_LAB_CPU_H

#include "arch.h"
#include "latency.h"
#include "list.h"
#include "sched_prio.h"
#include "spinlock.h"
#include "types.h"

#if ARCH_X86_64
#include "arch/x86_64/cpu.h"
#else
#error "Unsupported architecture"
#endif

/*
 * 每 CPU 控制块。
 *
 * `self` 必须是第一个成员：this_cpu() 读取存储在 GS:0 的指针，而
 * IA32_GS_BASE 指向该对象。被其他 CPU 读取的字段通过 include/atomic.h 访问；
 * 每 CPU 状态本身绝不能改用全局变量保存。必须在任何使用 this_cpu() 的代码
 * （包括 console 自旋锁）之前初始化 IA32_GS_BASE。
 */
#define MAX_CPUS 8U

#ifndef CONFIG_SMP_CPUS
#define CONFIG_SMP_CPUS 1U
#endif

#if CONFIG_SMP_CPUS < 1 || CONFIG_SMP_CPUS > MAX_CPUS
#error "CONFIG_SMP_CPUS must be between 1 and MAX_CPUS"
#endif

struct task;

struct cpu {
    struct cpu *self;
    uint32_t cpu_index;
    uint32_t apic_id;

    /*
     * 阶段 3/6/7a/7c 的调度器状态。current/idle 是每 CPU 的任务指针；
     * runq 是 fair 类运行队列（由 task.links.run 组成的链表），按 vruntime
     * 排序，存放 READY 的非 idle 任务。其他调度类可以增加自己的队列；
     * task.sched.on_rq 是通用的入队标志。idle 任务永不入队。rq_lock 保护
     * 各调度类队列、current/idle、由本 CPU 负责的任务状态转换以及每 CPU 睡眠
     * 队列；sleepq 存放带有活动 tick 超时的 BLOCKED 任务（task.links.sleep）。
     * finish_task 是前一个尚未被下一个任务签收上下文切换的任务；这也是 READY
     * 迁移必须检查 task.cpu.switching_out 的原因。next_task 是已经选出、
     * 即将发布为 current 的任务，供切换窗口的负载扫描使用，并在
     * sched_finish_switch() 签收时清除。上述内容全部由 sched_init() 初始化。
     */
    spinlock_t rq_lock;
    struct task *current;
    struct task *idle_task;
    struct task *finish_task; /* 尚未签收的前一个任务 */
    struct task *next_task;   /* 已选出、即将发布为 current 的任务 */
    list_t runq;             /* fair 运行队列（按 vruntime 排序） */
    list_t rt_queue[SCHED_RT_PRIO_LEVELS]; /* 阶段 8：RT FIFO/RR 队列 */
    uint64_t rt_bitmap[(SCHED_RT_PRIO_LEVELS + 63U) / 64U];
    list_t sleepq;
    list_t hrtimerq;         /* 带有高精度纳秒截止时间的 BLOCKED 任务 */

    uint32_t online;
    uint32_t self_ok;
    uint32_t ipi_count;
    uint32_t spurious_count;
    uint32_t idle_count;
    uint32_t breakpoint_count;

    /*
     * 阶段 4 的定时器/trap 调度。irq_depth 统计活跃的 trap 分发层数（这样
     * 调度器可以拒绝来自 IRQ 上下文的调用）；timer_ticks 由定时器 ISR 递增；
     * ISR 仅在当前调度类 tick 钩子/事件要求时置位 need_resched，随后由 trap
     * 返回路径消费。trap_sched_count 统计该返回路径做出的调度决策数。
     */
    uint32_t irq_depth;
    uint32_t need_resched;
    uint32_t timer_ticks;
    uint32_t trap_sched_count;
    uint32_t resched_ipi_count;

    /* 阶段 8a 的高精度定时器状态。 */
    uint64_t timer_next_tick_ns;   /* 下一个 1kHz tick 的绝对截止时间 */
    uint64_t timer_armed_deadline_ns; /* 最近一次编程的绝对截止时间 */
    uint32_t timer_oneshot;        /* 1：LAPIC TSC-deadline one-shot 模式 */

    struct latency_stats latency;  /* 常开的唤醒/tick/timerlat 统计 */
};

extern struct cpu cpus[MAX_CPUS];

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
