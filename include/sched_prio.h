#ifndef TASK_LAB_SCHED_PRIO_H
#define TASK_LAB_SCHED_PRIO_H

#include "types.h"

/*
 * 调度策略和 RT 优先级常量（阶段 8）。
 * RT 优先级范围为 1..99，数值越大优先级越高。NORMAL 使用 fair 权重/vruntime；
 * 当 rt_mutex 优先级继承赋予任务 pi.priority 时，NORMAL 任务会临时成为有效 RT。
 */
enum task_sched_policy {
    TASK_SCHED_NORMAL = 0,
    TASK_SCHED_FIFO,
    TASK_SCHED_RR
};

#define SCHED_RT_PRIO_MIN        1U
#define SCHED_RT_PRIO_MAX        99U
#define SCHED_RT_PRIO_LEVELS     (SCHED_RT_PRIO_MAX + 1U)
#define SCHED_RR_QUANTUM_TICKS   10U

#endif /* TASK_LAB_SCHED_PRIO_H */
