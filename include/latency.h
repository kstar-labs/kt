#ifndef TASK_LAB_LATENCY_H
#define TASK_LAB_LATENCY_H

#include "kt/types.h"

struct kt_task;

/*
 * 常开、低开销的调度/定时器延迟观测（阶段 8a）。
 *
 * - wake->run：kt_sched_wake_locked() 记录 task.timing.wake_ns；调度器在任务被
 *   选中时结算该次测量。
 * - tick_gap：真实 1 kHz 定时器 tick 之间的 TSC 间隔。
 * - timer_irq：到期的高精度睡眠任务从截止时间到定时器 ISR 入口的延迟。
 * - switches：kt_sched_schedule() 执行的上下文切换次数。
 *
 * 计数器位于宿主每 CPU 状态中（task-lab 参考宿主为 struct host_cpu），且仅由
 * 本地 CPU 更新。它们只是诊断数据，不构成硬实时保证。
 */
struct latency_stats {
    uint64_t wake_count;
    uint64_t wake_min_ns;
    uint64_t wake_max_ns;
    uint64_t wake_sum_ns;
    uint64_t wake_last_ns;

    uint64_t tick_count;
    uint64_t tick_gap_min_ns;
    uint64_t tick_gap_max_ns;
    uint64_t tick_gap_sum_ns;
    uint64_t tick_gap_last_ns;
    uint64_t last_tick_ns;

    uint64_t timer_irq_count;
    uint64_t timer_irq_min_ns;
    uint64_t timer_irq_max_ns;
    uint64_t timer_irq_sum_ns;
    uint64_t timer_irq_last_ns;

    uint64_t switches;
};

void latency_reset_current(void);
const struct latency_stats *latency_current_stats(void);

/* 记录/完成任务的 wake->run 测量。 */
void latency_mark_wake(struct kt_task *task);
void latency_mark_run(struct kt_task *task, uint64_t now_ns);

/* 定时器侧观测。 */
void latency_tick(uint64_t now_ns);
void latency_timer_irq(uint64_t latency_ns);
void latency_switch(void);

#endif /* TASK_LAB_LATENCY_H */
