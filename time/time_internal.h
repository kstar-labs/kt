#ifndef TASK_LAB_TIME_INTERNAL_H
#define TASK_LAB_TIME_INTERNAL_H

#include "kernel_cpu.h"
#include "kernel_port.h"
#include "list.h"
#include "types.h"

/*
 * 时间模块的每 CPU 状态。它不寄居在调度器的 struct cpu 中：
 * tick 计数、hrtimer 队列和虚拟定时器状态都由时间模块拥有。
 *
 * hrtimer 队列与任务状态转换共享调度器的本地 rq_lock；时间模块的操作
 * 由调用方（任务/调度器）在持有该锁时进入。
 */
struct time_cpu {
    uint32_t timer_ticks;
    uint32_t timer_oneshot;
    uint64_t timer_next_tick_ns;
    uint64_t timer_armed_deadline_ns;
    list_t hrtimerq;
};

extern struct time_cpu time_cpus[MAX_CPUS];

static inline struct time_cpu *time_this_cpu(void)
{
    return &time_cpus[port_this_cpu()->cpu_index];
}

static inline struct time_cpu *time_cpu_of(uint32_t cpu_index)
{
    return &time_cpus[cpu_index];
}

#endif /* TASK_LAB_TIME_INTERNAL_H */
