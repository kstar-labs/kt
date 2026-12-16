#ifndef TASK_LAB_KERNEL_CPU_H
#define TASK_LAB_KERNEL_CPU_H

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
 *
 * 该结构只保留调度运行时需要的数据。宿主硬件、异常、定时器硬件、诊断和
 * latency 统计属于宿主每 CPU 状态（task-lab 参考宿主放在 include/cpu.h 的
 * struct host_cpu 中），不再混入这里。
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
 *     成为 current 的任务，用于切换窗口的负载扫描；
 *   - online/need_resched/timer_ticks 是集成状态：宿主分别通过
 *     sched_cpu_set_online()/sched_request_resched()/sched_tick_event() 事件更新，
 *     不再直接写字段。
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
    struct cpu *self;       /* port 每 CPU 寻址使用的自指针，保持在首位 */
    uint32_t cpu_index;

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
    uint32_t need_resched;
    uint32_t timer_ticks;
};

extern struct cpu cpus[MAX_CPUS];

#endif /* TASK_LAB_KERNEL_CPU_H */
