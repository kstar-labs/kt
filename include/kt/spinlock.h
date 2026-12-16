#ifndef KT_SPINLOCK_H
#define KT_SPINLOCK_H

#include "kt/types.h"

/*
 * 自旋锁对象。IRQ 标志刻意不放在锁内：使用 irqsave 时，标志保存在调用者
 * 的局部变量中，因此不可能把某个 CPU 的 unlock 与另一个 CPU 保存的标志错误
 * 配对。锁字段是唯一成员。
 *
 * 实现位于 kernel/locking/spinlock.c：锁字是带 acquire/release 顺序的 0/1
 * 原子交换，kt_spin_lock/kt_spin_unlock 同时维护调用任务的 preempt_count。
 */
typedef struct kt_spinlock {
    uint32_t lock;
} kt_spinlock_t;

#define KT_SPINLOCK_INIT { .lock = 0U }

void kt_spinlock_init(kt_spinlock_t *lock);
void kt_spin_lock(kt_spinlock_t *lock);
void kt_spin_unlock(kt_spinlock_t *lock);
void kt_spin_lock_irqsave(kt_spinlock_t *lock, uint64_t *flags);
void kt_spin_unlock_irqrestore(kt_spinlock_t *lock, uint64_t flags);

#endif /* KT_SPINLOCK_H */
