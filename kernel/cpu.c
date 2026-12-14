#include "cpu.h"

#include "atomic.h"
#include "console.h"
#include "lapic.h"
#include "panic.h"

_Static_assert(offsetof(struct cpu, self) == 0,
               "this_cpu() expects self at GS:0");

struct cpu cpus[MAX_CPUS];

void cpu_init_local(uint32_t cpu_index)
{
    struct cpu *me;

    if (cpu_index >= MAX_CPUS)
        panic("cpu index %u out of range", cpu_index);

    me = &cpus[cpu_index];
    me->self = me;
    me->cpu_index = cpu_index;
    arch_set_gs_base((uintptr_t)me);

    if (this_cpu() != me)
        panic("cpu %u: GS base self-check failed", cpu_index);

    atomic_store_release_u32(&me->self_ok, 1U);
}

void cpu_init_bsp(void)
{
    struct cpu *me = this_cpu();

    if (me != &cpus[0])
        panic("cpu_init_bsp called on a non-BSP GS");

    lapic_init();
    me->apic_id = lapic_id();

    console_printf("cpu %u: online apic_id=%u\n", me->cpu_index, me->apic_id);

    atomic_store_release_u32(&me->online, 1U);
}

NORETURN void cpu_idle_loop(void)
{
    for (;;) {
        atomic_fetch_add_u32(&this_cpu()->idle_count, 1U);
        arch_irq_enable_and_halt();
    }
}
