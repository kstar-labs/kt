#include "kt/kernel_port.h"
#include "kt/preempt.h"
#include "kt/types.h"

uint32_t cbmc_spin_irq_enabled = 1U;
uint32_t cbmc_spin_preempt_depth;

void kt_preempt_disable(void)
{
    cbmc_spin_preempt_depth++;
}

void kt_preempt_enable(void)
{
    if (cbmc_spin_preempt_depth > 0U)
        cbmc_spin_preempt_depth--;
}

uint64_t kt_port_irq_save(void)
{
    uint64_t flags = (uint64_t)cbmc_spin_irq_enabled;

    cbmc_spin_irq_enabled = 0U;
    return flags;
}

void kt_port_irq_restore(uint64_t flags)
{
    cbmc_spin_irq_enabled = (flags & 1U) != 0U;
}

void kt_port_cpu_relax(void)
{
}
