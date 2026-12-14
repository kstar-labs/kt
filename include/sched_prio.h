#ifndef TASK_LAB_SCHED_PRIO_H
#define TASK_LAB_SCHED_PRIO_H

#include "types.h"

/*
 * Scheduling policy and RT priority constants (phase 8).
 * RT priority is 1..99, larger is higher.  NORMAL uses fair weight/vruntime;
 * a NORMAL task temporarily becomes effective-RT when rt_mutex inheritance
 * gives it a pi.priority.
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
