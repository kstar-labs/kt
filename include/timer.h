#ifndef TASK_LAB_TIMER_H
#define TASK_LAB_TIMER_H

#include "types.h"

/*
 * 以 TIMER_TICK_HZ 运行的每 CPU tick 策略（周期模式，或在 TSC-deadline
 * one-shot 定时器内部产生 1kHz tick）。BSP 在启动 AP 之前标定一次 LAPIC
 * 定时器；随后每个 CPU 都启动自己的定时器。tick 处理程序负责使本地睡眠队列中
 * 的截止时间到期，调用 sched_tick() 做调度类记账，并且只在调度类钩子报告需要
 * 重新调度（或其他事件要求）时置位 need_resched，但从不调用调度器。
 */
#define TIMER_TICK_HZ 1000U
#define TIMER_TICK_PERIOD_NS (1000000000ULL / TIMER_TICK_HZ)

/*
 * 针对绝对 timer_ticks 截止时间的回绕安全比较。
 * 一旦 now 到达或超过 deadline 就返回 true。
 *
 * 只对 now 与 deadline 的距离小于半个 uint32_t 域（约 2^31-1 tick）的情况
 * 有效；相对 timeout 大于该范围时，调用方必须拆分或使用绝对时间 API。
 */
static inline bool timer_tick_reached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

/*
 * 在 BSP 标定之后启动本 CPU 的定时器。调用者必须已初始化本 CPU 的调度器并关闭
 * 中断；定时器 LVT 会被解除屏蔽，而 IF 保持 0，直到某个任务或 idle 循环开启
 * 中断。
 */
void timer_start(void);

/*
 * 定时器 ISR 入口（由 trap_handle 在 IF=0 时调用）。在 TSC-deadline one-shot
 * 模式下，它区分到期的 1kHz tick 与更早到期的高精度截止时间，仅对真正的 tick
 * 执行 tick 记账，处理到期的 hrtimer 睡眠任务，并重新编程下一个事件。在周期
 * 模式回退下，每次定时器中断都是一个 tick。该函数永不调度。
 */
void timer_interrupt(void);

/* 本 CPU 使用 TSC-deadline one-shot 模式时为 1。 */
bool timer_oneshot_enabled(void);

/*
 * 重新计算 min(next tick, earliest hrtimer)，并编程本 CPU 的定时器。要求调用者
 * 在 IF=0 时持有本地 cpu->rq_lock（或处于等效的本地临界区），因为该函数会读取
 * cpu->hrtimerq。
 */
void timer_rearm_locked(void);

#endif /* TASK_LAB_TIMER_H */
