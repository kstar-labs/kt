#include "kt/spinlock.h"
#include "kt/types.h"

extern uint32_t cbmc_spin_irq_enabled;
extern uint32_t cbmc_spin_preempt_depth;

/*
 * CBMC harness for the real spinlock.c implementation.
 *
 * It checks lock/unlock ownership through the lock word and the required
 * preemption/IRQ save-restore discipline. True concurrent spinning/atomic
 * interleavings are represented by Spinlock.tla; this harness covers the
 * concrete sequential C paths.
 */
int main(void)
{
    kt_spinlock_t lock;
    uint64_t flags;

    cbmc_spin_irq_enabled = 1U;
    cbmc_spin_preempt_depth = 0U;
    kt_spinlock_init(&lock);
    __CPROVER_assert(lock.lock == 0U, "spinlock init releases lock");

    kt_spin_lock(&lock);
    __CPROVER_assert(lock.lock == 1U, "plain spin_lock acquires lock word");
    __CPROVER_assert(cbmc_spin_preempt_depth == 1U,
                     "plain spin_lock disables preemption");
    __CPROVER_assert(cbmc_spin_irq_enabled == 1U,
                     "plain spin_lock leaves IRQ state unchanged");
    kt_spin_unlock(&lock);
    __CPROVER_assert(lock.lock == 0U, "plain spin_unlock releases lock word");
    __CPROVER_assert(cbmc_spin_preempt_depth == 0U,
                     "plain spin_unlock restores preemption");

    flags = 0U;
    kt_spin_lock_irqsave(&lock, &flags);
    __CPROVER_assert(flags == 1U, "irqsave sees enabled IRQ state");
    __CPROVER_assert(lock.lock == 1U, "irqsave acquires lock word");
    __CPROVER_assert(cbmc_spin_irq_enabled == 0U, "irqsave disables IRQ");
    __CPROVER_assert(cbmc_spin_preempt_depth == 1U,
                     "irqsave disables preemption");
    kt_spin_unlock_irqrestore(&lock, flags);
    __CPROVER_assert(lock.lock == 0U, "irqrestore releases lock word");
    __CPROVER_assert(cbmc_spin_irq_enabled == 1U, "irqrestore restores IRQ");
    __CPROVER_assert(cbmc_spin_preempt_depth == 0U,
                     "irqrestore restores preemption");

    /* Nested IRQ-save context: the saved flags must restore disabled state. */
    cbmc_spin_irq_enabled = 0U;
    kt_spin_lock_irqsave(&lock, &flags);
    __CPROVER_assert(flags == 0U, "nested irqsave records disabled state");
    __CPROVER_assert(cbmc_spin_irq_enabled == 0U,
                     "nested irqsave keeps IRQ disabled");
    kt_spin_unlock_irqrestore(&lock, flags);
    __CPROVER_assert(cbmc_spin_irq_enabled == 0U,
                     "nested irqrestore keeps IRQ disabled");
    __CPROVER_assert(lock.lock == 0U, "nested release clears lock word");

    return 0;
}
