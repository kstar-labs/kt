#ifndef TASK_LAB_SPINLOCK_H
#define TASK_LAB_SPINLOCK_H

#include "arch.h"
#include "types.h"

/*
 * 自旋锁对象。IRQ 标志刻意不放在锁内：使用 irqsave 时，标志保存在调用者
 * 的局部变量中，因此不可能把某个 CPU 的 unlock 与另一个 CPU 保存的标志错误
 * 配对。锁字段是唯一成员。
 */
typedef struct spinlock {
    uint32_t lock;
} spinlock_t;

#define SPINLOCK_INIT { .lock = 0U }

static inline void spinlock_init(spinlock_t *lock)
{
    lock->lock = 0U;
}

#if ARCH_X86_64
#include "arch/x86_64/spin_lock_impl.h"
#else
#error "Unsupported architecture"
#endif

#endif /* TASK_LAB_SPINLOCK_H */
