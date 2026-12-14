#include "preempt.h"

#include "arch/x86_64/cpu.h"
#include "atomic.h"
#include "cpu.h"
#include "panic.h"
#include "sched.h"
#include "task.h"
#include "trap.h"
#include "types.h"

void preempt_disable(void)
{
    struct task *cur = this_cpu()->current;

    if (cur != NULL)
        cur->preempt_count++;
}

void preempt_enable(void)
{
    struct cpu *cpu = this_cpu();
    struct task *cur = cpu->current;
    uint64_t flags;

    if (cur == NULL)
        return;
    if (cur->preempt_count == 0U)
        panic("preempt_enable: underflow on task %u", cur->id);

    cur->preempt_count--;
    if (cur->preempt_count != 0U)
        return;

    if (in_irq_context())
        return;
    if (!arch_irq_enabled())
        return;
    if (atomic_load_acquire_u32(&cpu->need_resched) == 0U)
        return;

    /*
     * Close the window between the need_resched check and the switch.
     * sched_schedule() is entered with interrupts disabled and restores
     * its own zero flags on return; we restore the caller's IF after it.
     */
    flags = arch_irq_save();
    if (atomic_load_acquire_u32(&cpu->need_resched) != 0U)
        sched_schedule();
    arch_irq_restore(flags);
}

bool preemptible(void)
{
    struct cpu *cpu = this_cpu();

    return cpu->irq_depth == 0U &&
           (cpu->current == NULL || cpu->current->preempt_count == 0U);
}
