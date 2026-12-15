#ifndef TASK_LAB_ARCH_X86_64_SPIN_LOCK_IMPL_H
#define TASK_LAB_ARCH_X86_64_SPIN_LOCK_IMPL_H

#include "arch/x86_64/cpu.h"
#include "atomic.h"
#include "preempt.h"
#include "types.h"

/*
 * x86_64 spinlock 实现。锁字是带 acquire/release 顺序的 0/1 原子交换；
 * 其余状态都由调用方保存。这些函数由 include/spinlock.h 在定义
 * spinlock_t 之后包含。
 */

static inline void spin_lock(spinlock_t *lock)
{
    preempt_disable();
    while (atomic_exchange_u32(&lock->lock, 1U) != 0U)
        arch_cpu_relax();
}

static inline void spin_unlock(spinlock_t *lock)
{
    atomic_store_release_u32(&lock->lock, 0U);
    preempt_enable();
}

static inline void spin_lock_irqsave(spinlock_t *lock, uint64_t *flags)
{
    *flags = arch_irq_save();
    spin_lock(lock);
}

static inline void spin_unlock_irqrestore(spinlock_t *lock, uint64_t flags)
{
    /* 在 IF 仍然关闭时完成释放 + preempt_enable，然后恢复 flags。
     * 因此 preempt_enable() 会把任何挂起的 need_resched 留给在这一刻
     * 变得可投递的定时器 IRQ。 */
    spin_unlock(lock);
    arch_irq_restore(flags);
}

#endif /* TASK_LAB_ARCH_X86_64_SPIN_LOCK_IMPL_H */
