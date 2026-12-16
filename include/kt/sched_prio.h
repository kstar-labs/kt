#ifndef KT_SCHED_PRIO_H
#define KT_SCHED_PRIO_H

#include "kt/types.h"

/*
 * 调度策略和 RT 优先级常量（阶段 8）。
 * RT 优先级范围为 1..99，数值越大优先级越高。NORMAL 使用 fair 权重/vruntime；
 * 当 rt_mutex 优先级继承赋予任务 pi.priority 时，NORMAL 任务会临时成为有效 RT。
 */
enum kt_task_sched_policy {
    KT_TASK_SCHED_NORMAL = 0,
    KT_TASK_SCHED_FIFO,
    KT_TASK_SCHED_RR
};

#define KT_SCHED_RT_PRIO_MIN        1U
#define KT_SCHED_RT_PRIO_MAX        99U
#define KT_SCHED_RT_PRIO_LEVELS     (KT_SCHED_RT_PRIO_MAX + 1U)
#define KT_SCHED_RR_QUANTUM_TICKS   10U

#endif /* KT_SCHED_PRIO_H */
