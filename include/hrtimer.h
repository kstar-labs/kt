#ifndef TASK_LAB_HRTIMER_H
#define TASK_LAB_HRTIMER_H

#include "types.h"

struct cpu;
struct task;

/*
 * 面向 TSC-deadline LAPIC 定时器的高精度睡眠/事件支持。
 *
 * 调用 task_sleep_until_ns() 的任务在 BLOCKED 期间链接到 cpu.hrtimerq；本地
 * 定时器 ISR 在 rq_lock 下处理到期的截止时间并唤醒相应任务。该队列独立于
 * tick 超时使用的 sleepq。已进入高精度睡眠的任务在被唤醒前不会迁移（其截止
 * 时间保存在源 CPU 队列中），这与 cyclictest 风格测量所用的 pinned 执行模型
 * 一致。
 */
uint64_t hrtimer_next_deadline_ns_locked(struct cpu *cpu);
bool hrtimer_expire_locked(struct cpu *cpu, uint64_t isr_now_ns);
void hrtimer_cancel_locked(struct cpu *cpu, struct task *task);
bool hrtimer_available(void);

#endif /* TASK_LAB_HRTIMER_H */
