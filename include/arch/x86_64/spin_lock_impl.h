#ifndef TASK_LAB_ARCH_X86_64_SPIN_LOCK_IMPL_H
#define TASK_LAB_ARCH_X86_64_SPIN_LOCK_IMPL_H

#include "arch/x86_64/cpu.h"
#include "atomic.h"
#include "preempt.h"
#include "types.h"

/*
 * x86_64 spinlock implementation.  The lock word is a 0/1 atomic exchange
 * with acquire/release ordering; all other state is in the caller.  These
 * functions are included by include/spinlock.h after spinlock_t is defined.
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
    /* Release + preempt_enable while IF is still off, then restore flags.
     * preempt_enable() therefore leaves any pending need_resched to the
     * timer IRQ that becomes deliverable here. */
    spin_unlock(lock);
    arch_irq_restore(flags);
}

#endif /* TASK_LAB_ARCH_X86_64_SPIN_LOCK_IMPL_H */
