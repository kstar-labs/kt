#ifndef TASK_LAB_DELAY_H
#define TASK_LAB_DELAY_H

#include "kt/types.h"

/*
 * 启动期的忙等延迟。它们不属于定时器中断子系统：
 * 启动流程需要 INIT-SIPI 间隔，LAPIC 标定也需要短暂等待。
 * 时间基准标定之后，实现使用 TSC，在此之前则回退到 PIT channel 2。
 * PIT 回退路径会直接驱动 PIT，因此 AP 不得调用这些函数。
 */
void arch_delay_us(uint32_t us);
void arch_delay_ms(uint32_t ms);

#endif /* TASK_LAB_DELAY_H */
