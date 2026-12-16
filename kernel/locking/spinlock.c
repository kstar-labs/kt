#include "kt/spinlock.h"

#include "kt/atomic.h"
#include "kt/kernel_port.h"
#include "kt/preempt.h"
#include "kt/types.h"

/*
 * 可移植 spinlock 实现。锁字是带 acquire/release 顺序的 0/1 原子交换；
 * 其余状态都由调用方保存。函数在任务上下文或关中断上下文中都可用。
 */

void kt_spinlock_init(kt_spinlock_t *lock)
{
    lock->lock = 0U;
}

void kt_spin_lock(kt_spinlock_t *lock)
{
    kt_preempt_disable();
    while (kt_atomic_exchange_u32(&lock->lock, 1U) != 0U)
        kt_port_cpu_relax();
}

void kt_spin_unlock(kt_spinlock_t *lock)
{
    kt_atomic_store_release_u32(&lock->lock, 0U);
    kt_preempt_enable();
}

void kt_spin_lock_irqsave(kt_spinlock_t *lock, uint64_t *flags)
{
    *flags = kt_port_irq_save();
    kt_spin_lock(lock);
}

void kt_spin_unlock_irqrestore(kt_spinlock_t *lock, uint64_t flags)
{
    /*
     * 在本地中断仍然关闭时完成释放 + kt_preempt_enable，然后恢复 flags。
     * 因此 kt_preempt_enable() 会把任何挂起的 need_resched 留给在这一刻
     * 变得可投递的定时器 IRQ。
     */
    kt_spin_unlock(lock);
    kt_port_irq_restore(flags);
}
