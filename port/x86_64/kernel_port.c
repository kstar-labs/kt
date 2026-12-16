#include "kt/kernel_port.h"

#include "arch/x86_64/switch.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "trap.h"
#include "kt/types.h"

extern uint8_t boot_stack_bottom[];
extern uint8_t boot_stack_top[];

uint64_t kt_port_irq_save(void)
{
    return arch_irq_save();
}

void kt_port_irq_restore(uint64_t flags)
{
    arch_irq_restore(flags);
}

void kt_port_irq_enable(void)
{
    arch_irq_enable();
}

bool kt_port_irq_enabled(void)
{
    return arch_irq_enabled();
}

bool kt_port_irq_flags_enabled(uint64_t flags)
{
    return arch_irq_flags_enabled(flags);
}

void kt_port_cpu_relax(void)
{
    arch_cpu_relax();
}

struct kt_cpu *kt_port_this_cpu(void)
{
    return this_cpu();
}

bool kt_port_in_irq_context(void)
{
    return in_irq_context();
}

void kt_port_context_switch(struct kt_task *prev, struct kt_task *next)
{
    arch_context_switch(prev, next);
}

void kt_port_task_init_context(struct kt_task *task)
{
    arch_task_init_context(task);
}

void kt_port_send_resched_ipi(uint32_t cpu_index)
{
    if (cpu_index >= KT_CONFIG_SMP_CPUS || cpu_index >= KT_MAX_CPUS)
        panic("port_send_resched_ipi: invalid cpu %u", cpu_index);

    lapic_send_ipi(host_cpus[cpu_index].apic_id, (uint8_t)TRAP_VECTOR_RESCHED);
}

void kt_port_boot_stack_bounds(uintptr_t *stack_low, uintptr_t *stack_high)
{
    if (stack_low == NULL || stack_high == NULL)
        panic("port_boot_stack_bounds: null output");

    *stack_low = (uintptr_t)boot_stack_bottom;
    *stack_high = (uintptr_t)boot_stack_top;
}
