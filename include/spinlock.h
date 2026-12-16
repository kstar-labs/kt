#ifndef TASK_LAB_SPINLOCK_H
#define TASK_LAB_SPINLOCK_H

#include "types.h"

/*
 * 自旋锁对象。IRQ 标志刻意不放在锁内：使用 irqsave 时，标志保存在调用者
 * 的局部变量中，因此不可能把某个 CPU 的 unlock 与另一个 CPU 保存的标志错误
 * 配对。锁字段是唯一成员。
 *
 * 实现位于 kernel/locking/spinlock.c：锁字是带 acquire/release 顺序的 0/1
 * 原子交换，spin_lock/spin_unlock 同时维护调用任务的 preempt_count。
 */
typedef struct spinlock {
    uint32_t lock;
} spinlock_t;

#define SPINLOCK_INIT { .lock = 0U }

void spinlock_init(spinlock_t *lock);
void spin_lock(spinlock_t *lock);
void spin_unlock(spinlock_t *lock);
void spin_lock_irqsave(spinlock_t *lock, uint64_t *flags);
void spin_unlock_irqrestore(spinlock_t *lock, uint64_t flags);

#endif /* TASK_LAB_SPINLOCK_H */
