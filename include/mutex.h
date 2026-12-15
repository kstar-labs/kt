#ifndef TASK_LAB_MUTEX_H
#define TASK_LAB_MUTEX_H

#include "list.h"
#include "spinlock.h"
#include "types.h"

struct task;

/*
 * 简单的非递归睡眠 mutex（阶段 6）。
 *
 * mutex 内部的锁保护 owner + waiters；条件检查、等待者插入和 state=BLOCKED
 * 都在该锁下完成，因此并发的 unlock 无法在条件检查和睡眠之间插入。它不支持 PI、
 * 递归，也不做乐观自旋：mutex_lock() 要么取得空闲的 mutex，要么阻塞。
 */
typedef struct mutex {
    spinlock_t lock;         /* 保护 owner + waiters */
    struct task *owner;
    list_t waiters;          /* task.links.wait 链表，FIFO */
} mutex_t;

void mutex_init(mutex_t *mutex);

/* 获取 mutex，若未空闲则睡眠等待。仅限任务上下文。 */
void mutex_lock(mutex_t *mutex);

/* 释放当前任务持有的 mutex，并唤醒一个等待者。 */
void mutex_unlock(mutex_t *mutex);

#endif /* TASK_LAB_MUTEX_H */
