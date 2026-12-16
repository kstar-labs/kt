#ifndef TASK_LAB_RT_MUTEX_H
#define TASK_LAB_RT_MUTEX_H

#include "list.h"
#include "types.h"

struct task;

/*
 * 支持优先级继承的睡眠 mutex（阶段 8）。
 *
 * 所有 PI 状态由 kernel/locking/mutex_rt.c 中的一把全局自旋锁保护。加锁顺序为
 * rt_mutex 全局 PI 锁 -> rq_lock；调度器从不获取 PI 锁。任务通过
 * m->held_node（位于 task.pi.held_locks）持有 mutex，并通过 task.links.wait
 * 最多等待一个 mutex。
 *
 * 所有权会直接转移给最高优先级的等待者。owner 的临时 pi.priority 是其所持有的
 * 所有 rt_mutex 上等待者优先级的最大值；传播沿 owner->pi.blocked_on 链进行。
 * 基础优先级、调度类和 FIFO/RR 策略永远不会被覆盖。
 */
typedef struct rt_mutex {
    struct task *owner;
    list_t waiters;          /* 按 task.pi.waiter_prio 排序，高优先级在前 */
    list_node_t held_node;   /* 链接到 owner->pi.held_locks */
} rt_mutex_t;

void rt_mutex_init(rt_mutex_t *mutex);

/* 获取 mutex；若暂不可得，则带优先级继承地睡眠，直到获得所有权。 */
void rt_mutex_lock(rt_mutex_t *mutex);

/* 非阻塞获取；仅当 mutex 空闲时返回 true。 */
bool rt_mutex_trylock(rt_mutex_t *mutex);

/* 释放并转移所有权。调用者不是 owner 时返回 false。 */
bool rt_mutex_unlock(rt_mutex_t *mutex);

/*
 * 当 @task 阻塞在 rt_mutex_lock 中时返回 true。阶段 8 会拒绝对这类任务做
 * 亲和性迁移：PI 图、等待链表和直接的所有权转移都假设被阻塞的任务不会在 CPU 间
 * 迁移。
 */
bool rt_mutex_task_is_waiting(struct task *task);

#endif /* TASK_LAB_RT_MUTEX_H */
