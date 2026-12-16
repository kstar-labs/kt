#ifndef KT_PREEMPT_H
#define KT_PREEMPT_H

#include "kt/types.h"

/*
 * 阶段 5 的抢占控制。
 *
 * preempt_count 位于 struct kt_task 中（不是每 CPU）：它必须随任务跨切换保留。
 * 当 count > 0 时，定时器 IRQ 仍会发生，但 trap 返回时的抢占被抑制。当 count
 * 归零时，若本地中断已经使能，kt_preempt_enable() 会消费待处理的 need_resched；当释放
 * irqsave 锁时，中断状态会在之后恢复，而待处理的定时器 IRQ 则由 trap 返回钩子消费。
 *
 * 在调度器拥有 current 任务之前（早期启动阶段），kt_preempt_disable() 没有任务
 * 可供记录，因此是空操作。
 */
void kt_preempt_disable(void);
void kt_preempt_enable(void);

/* 当当前 CPU 不在 IRQ 上下文，且当前任务的 preempt_count == 0（或尚无 current
 * 任务）时返回 true。 */
bool kt_preemptible(void);

#endif /* KT_PREEMPT_H */
