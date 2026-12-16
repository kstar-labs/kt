#ifndef KT_TIMER_H
#define KT_TIMER_H

#include "kt/types.h"

/*
 * 以 KT_TIMER_TICK_HZ 运行的每 CPU tick 策略（周期模式，或在 one-shot 定时器
 * 内部产生 1kHz tick）。时间模块拥有 tick 计数和虚拟定时器状态，硬件时钟
 * 读取与定时器编程由时间端口提供。tick 处理程序负责使本地睡眠队列中的截止
 * 时间到期、递增时间模块 tick 计数、调用 kt_sched_tick() 做调度类记账，并在需要
 * 时请求重调度，但从不调用调度器。
 */
#define KT_TIMER_TICK_HZ 1000U
#define KT_TIMER_TICK_PERIOD_NS (1000000000ULL / KT_TIMER_TICK_HZ)

/*
 * 时间模块的每 CPU tick 计数。kt_timer_ticks_current() 读取当前 CPU，
 * kt_timer_ticks_of() 读取指定 CPU；返回的计数用于相对超时和回绕安全比较。
 */
uint32_t kt_timer_ticks_current(void);
uint32_t kt_timer_ticks_of(uint32_t cpu_index);

/*
 * 针对绝对 timer_ticks 截止时间的回绕安全比较。
 * 一旦 now 到达或超过 deadline 就返回 true。
 *
 * 只对 now 与 deadline 的距离小于半个 uint32_t 域（约 2^31-1 tick）的情况
 * 有效；相对 timeout 大于该范围时，调用方必须拆分或使用绝对时间 API。
 */
static inline bool kt_timer_tick_reached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

/*
 * 在 BSP 标定之后启动本 CPU 的定时器，并初始化本 CPU 的时间模块状态
 * （tick 计数、hrtimer 队列和虚拟定时器）。调用者必须已初始化本 CPU 的
 * 调度器并关闭中断；硬件定时器会被启动，而 IF 保持 0，直到某个任务或
 * idle 循环开启中断。
 */
void kt_timer_start(void);

/*
 * 时间模块的定时器 ISR 逻辑（由时间端口在 IF=0 时调用）。在 one-shot 模式下
 * 它区分到期的 1kHz tick 与更早到期的高精度截止时间，仅对真正的 tick 执行
 * tick 计数和调度器 tick 事件，处理到期的 hrtimer 睡眠任务，并重新编程下一个
 * 事件。在周期回退下，每次定时器中断都是一个 tick。该函数永不调度。
 */
void kt_timer_interrupt(void);

/* 本 CPU 使用 one-shot 模式时为 1。 */
bool kt_timer_oneshot_enabled(void);

/*
 * 重新计算 min(next tick, earliest hrtimer)，并编程本 CPU 的定时器。要求调用者
 * 在 IF=0 时持有本地 cpu->rq_lock（或处于等效的本地临界区），因为该函数会读取
 * 时间模块的 hrtimer 队列。
 */
void kt_timer_rearm_locked(void);

#endif /* KT_TIMER_H */
