#include "spinlock.h"

#include "atomic.h"
#include "kernel_port.h"
#include "preempt.h"
#include "types.h"

/*
 * 可移植 spinlock 实现。锁字是带 acquire/release 顺序的 0/1 原子交换；
 * 其余状态都由调用方保存。函数在任务上下文或关中断上下文中都可用。
 */

void spinlock_init(spinlock_t *lock)
{
    lock->lock = 0U;
}

void spin_lock(spinlock_t *lock)
{
    preempt_disable();
    while (atomic_exchange_u32(&lock->lock, 1U) != 0U)
        port_cpu_relax();
}

void spin_unlock(spinlock_t *lock)
{
    atomic_store_release_u32(&lock->lock, 0U);
    preempt_enable();
}

void spin_lock_irqsave(spinlock_t *lock, uint64_t *flags)
{
    *flags = port_irq_save();
    spin_lock(lock);
}

void spin_unlock_irqrestore(spinlock_t *lock, uint64_t flags)
{
    /*
     * 在本地中断仍然关闭时完成释放 + preempt_enable，然后恢复 flags。
     * 因此 preempt_enable() 会把任何挂起的 need_resched 留给在这一刻
     * 变得可投递的定时器 IRQ。
     */
    spin_unlock(lock);
    port_irq_restore(flags);
}
