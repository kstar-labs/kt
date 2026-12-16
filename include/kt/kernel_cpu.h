#ifndef KT_KERNEL_CPU_H
#define KT_KERNEL_CPU_H

#include "kt/list.h"
#include "kt/sched_prio.h"
#include "kt/spinlock.h"
#include "kt/types.h"

/*
 * 任务/调度运行时的每 CPU 控制块。
 *
 * 运行时在 kernel/kernel_cpu.c 中持有 kt_cpus[] 数组；宿主在 CPU 启动时初始化
 * 每 CPU 身份字段，port 通过 kt_port_this_cpu() 返回当前实例。self 必须保持在
 * 首位，供移植层实现自己的每 CPU 寻址（x86_64 参考实现使用 GS:0）。
 *
 * 该结构只保留调度运行时需要的数据。宿主的 APIC、异常/中断统计、诊断和
 * latency 属于宿主每 CPU 状态（task-lab 参考宿主放在 include/cpu.h 的
 * struct host_cpu 中）；tick/hrtimer 状态由时间模块拥有，硬件时钟和定时器
 * 由时间端口提供。
 *
 * 每 CPU 的调度器状态：
 *   - current/idle 是每 CPU 的任务指针；
 *   - runq 是 fair 类运行队列（由 task.links.run 组成），按 vruntime 排序；
 *   - rt_queue/rt_bitmap 是 RT 优先级 1..99 的队列和位图；
 *   - sleepq 存放带活动 tick 超时的 BLOCKED 任务；高精度 deadline 队列
 *     由时间模块拥有；
 *   - rq_lock 保护各调度类队列、current/idle、由本 CPU 负责的任务状态转换
 *     以及每 CPU 睡眠队列（也是时间模块 hrtimer 队列的锁）；
 *   - finish_task 是前一个尚未被签收切换的任务；next_task 是已选出、尚未
 *     成为 current 的任务，用于切换窗口的负载扫描；
 *   - online/need_resched 是集成状态：宿主分别通过 kt_sched_cpu_set_online()/
 *     kt_sched_request_resched() 事件更新，不再直接写字段。tick 计数由时间模块
 *     拥有。
 * 这些字段由 kt_sched_init() 初始化，并由 kt_port_this_cpu() 绑定的 CPU 对象持有。
 */
#define KT_MAX_CPUS 8U

#ifndef KT_CONFIG_SMP_CPUS
#define KT_CONFIG_SMP_CPUS 1U
#endif

#if KT_CONFIG_SMP_CPUS < 1 || KT_CONFIG_SMP_CPUS > KT_MAX_CPUS
#error "KT_CONFIG_SMP_CPUS must be between 1 and KT_MAX_CPUS"
#endif

struct kt_task;

struct kt_cpu {
    struct kt_cpu *self;       /* port 每 CPU 寻址使用的自指针，保持在首位 */
    uint32_t cpu_index;

    kt_spinlock_t rq_lock;
    struct kt_task *current;
    struct kt_task *idle_task;
    struct kt_task *finish_task; /* 尚未签收的前一个任务 */
    struct kt_task *next_task;   /* 已选出、即将发布为 current 的任务 */
    kt_list_t runq;             /* fair 运行队列（按 vruntime 排序） */
    kt_list_t rt_queue[KT_SCHED_RT_PRIO_LEVELS]; /* RT FIFO/RR 队列 */
    uint64_t rt_bitmap[(KT_SCHED_RT_PRIO_LEVELS + 63U) / 64U];
    kt_list_t sleepq;

    uint32_t online;
    uint32_t need_resched;
};

extern struct kt_cpu kt_cpus[KT_MAX_CPUS];

#endif /* KT_KERNEL_CPU_H */
