#ifndef TASK_LAB_KERNEL_CPU_H
#define TASK_LAB_KERNEL_CPU_H

#include "latency.h"
#include "list.h"
#include "sched_prio.h"
#include "spinlock.h"
#include "types.h"

/*
 * 任务/调度运行时的每 CPU 控制块。
 *
 * 运行时在 kernel/kernel_cpu.c 中持有 cpus[] 数组；宿主在 CPU 启动时初始化
 * 每 CPU 身份字段，port 通过 port_this_cpu() 返回当前实例。self 必须保持在
 * 首位，供移植层实现自己的每 CPU 寻址（x86_64 参考实现使用 GS:0）。
 * self/cpu_index/apic_id、trap/硬件 timer 统计和 latency
 * 状态属于宿主侧字段；调度器核心只使用其中的运行时状态，后续阶段会进一步
 * 把宿主字段剥离到 port CPU 对象中。
 *
 * 每 CPU 的调度器状态：
 *   - current/idle 是每 CPU 的任务指针；
 *   - runq 是 fair 类运行队列（由 task.links.run 组成），按 vruntime 排序；
 *   - rt_queue/rt_bitmap 是 RT 优先级 1..99 的队列和位图；
 *   - sleepq 存放带活动 tick 超时的 BLOCKED 任务；
 *   - hrtimerq 存放带高精度纳秒截止时间的 BLOCKED 任务；
 *   - rq_lock 保护各调度类队列、current/idle、由本 CPU 负责的任务状态转换
 *     以及每 CPU 睡眠队列；
 *   - finish_task 是前一个尚未被签收切换的任务；next_task 是已选出、尚未
 *     成为 current 的任务，用于切换窗口的负载扫描。
 * 这些字段由 sched_init() 初始化，并由 port_this_cpu() 绑定的 CPU 对象持有。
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

    spinlock_t rq_lock;
    struct task *current;
    struct task *idle_task;
    struct task *finish_task; /* 尚未签收的前一个任务 */
    struct task *next_task;   /* 已选出、即将发布为 current 的任务 */
    list_t runq;             /* fair 运行队列（按 vruntime 排序） */
    list_t rt_queue[SCHED_RT_PRIO_LEVELS]; /* RT FIFO/RR 队列 */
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
     * trap 与 timer 侧字段：irq_depth 统计活跃的异常分发层数；
     * timer_ticks 由定时器 ISR 递增；need_resched 由 tick/IPI/唤醒路径置位，
     * 由 trap 返回路径消费。timer_* 硬件状态和 latency 统计属于宿主/时间
     * 配套层。
     */
    uint32_t irq_depth;
    uint32_t need_resched;
    uint32_t timer_ticks;
    uint32_t trap_sched_count;
    uint32_t resched_ipi_count;

    uint64_t timer_next_tick_ns;
    uint64_t timer_armed_deadline_ns;
    uint32_t timer_oneshot; /* 1：一次定时器模式 */

    struct latency_stats latency;
};

extern struct cpu cpus[MAX_CPUS];

#endif /* TASK_LAB_KERNEL_CPU_H */
