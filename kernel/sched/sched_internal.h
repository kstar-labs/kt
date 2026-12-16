#ifndef TASK_LAB_SCHED_INTERNAL_H
#define TASK_LAB_SCHED_INTERNAL_H

#include "kt/types.h"

struct kt_cpu;
struct kt_task;

/*
 * sched.c 与 sched_balance.c 之间共享的调度器内部接口。这不是公共契约；
 * sched.h/task.h 中的函数才是对外入口。双 CPU 运行队列操作仍然统一按 CPU
 * 编号升序获取 rq_lock。
 */
struct sched_cpu_pair_lock {
    struct kt_cpu *first;
    struct kt_cpu *second;
    uint64_t flags;
};

/* 以下两个包装函数要求已持有目标 CPU 的 rq_lock 且关中断。 */
void kt_sched_class_enqueue_locked(struct kt_cpu *cpu, struct kt_task *task);
void kt_sched_class_dequeue_locked(struct kt_cpu *cpu, struct kt_task *task);

/* 按 CPU 编号升序锁住 a/b；相同 CPU 时只锁一次。内部保存/恢复中断标志。 */
void kt_sched_lock_cpu_pair(struct kt_cpu *a, struct kt_cpu *b, struct sched_cpu_pair_lock *lock);
void kt_sched_unlock_cpu_pair(struct sched_cpu_pair_lock *lock);

void kt_sched_kick_cpu(struct kt_cpu *cpu);

/* 扫描在线 CPU 并选出 unpinned fair 任务应放置的最轻 CPU；自行加锁。 */
uint32_t kt_sched_choose_cpu_unpinned(void);

#endif /* TASK_LAB_SCHED_INTERNAL_H */
