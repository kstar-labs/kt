#ifndef KT_HRTIMER_H
#define KT_HRTIMER_H

#include "kt/types.h"

struct kt_cpu;
struct kt_task;

/*
 * 面向 one-shot 定时器的高精度睡眠/事件支持。
 *
 * 调用 kt_task_sleep_until_ns() 的任务在 BLOCKED 期间链接到时间模块的每 CPU
 * hrtimer 队列；本地定时器 ISR 在 rq_lock 下处理到期的截止时间并唤醒相应
 * 任务。该队列独立于 tick 超时使用的调度器 sleepq。已进入高精度睡眠的任务
 * 在被唤醒前不会迁移（其截止时间保存在源 CPU 队列中），这与 cyclictest 风格
 * 测量所用的 pinned 执行模型一致。
 *
 * 队列由调度器 rq_lock 保护；*_locked 接口要求调用方持有该锁。
 */
uint64_t kt_hrtimer_next_deadline_ns_locked(struct kt_cpu *cpu);
bool kt_hrtimer_expire_locked(struct kt_cpu *cpu, uint64_t isr_now_ns);
void kt_hrtimer_cancel_locked(struct kt_cpu *cpu, struct kt_task *task);
void kt_hrtimer_start_locked(struct kt_cpu *cpu, struct kt_task *task,
                          uint64_t deadline_ns);
bool kt_hrtimer_queue_empty(struct kt_cpu *cpu);
bool kt_hrtimer_available(void);

#endif /* KT_HRTIMER_H */
