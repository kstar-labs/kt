#include "cpu.h"

#include "ap_boot.h"
#include "atomic.h"
#include "console.h"
#include "lapic.h"
#include "panic.h"
#include "trap.h"
#include "wait.h"

_Static_assert(offsetof(struct cpu, self) == 0,
               "this_cpu() expects self at GS:0");

#define AP_STACK_SIZE 16384U
#define AP_ONLINE_TIMEOUT_MS 1000U

struct cpu cpus[MAX_CPUS];

/*
 * APs use slots 1..CONFIG_SMP_CPUS-1; slot 0 is unused because the BSP
 * still runs on the boot stack.  The BSP's stack is the per-CPU stack for
 * CPU0 for now; task stacks arrive in phase 2.
 */
static uint8_t ap_stacks[CONFIG_SMP_CPUS][AP_STACK_SIZE] ALIGNED(16);

static uintptr_t ap_stack_top(uint32_t cpu_index)
{
    return (uintptr_t)&ap_stacks[cpu_index][AP_STACK_SIZE];
}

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

NORETURN void cpu_ap_entry(uint32_t cpu_index)
{
    struct cpu *me;

    if (cpu_index == 0U || cpu_index >= CONFIG_SMP_CPUS)
        panic("invalid AP cpu index %u", cpu_index);

    /* GS base first, then the shared IDT, then this CPU's LAPIC. */
    cpu_init_local(cpu_index);
    idt_load();
    lapic_init();

    me = this_cpu();
    me->apic_id = lapic_id();
    console_printf("cpu %u: online apic_id=%u\n", me->cpu_index, me->apic_id);
    atomic_store_release_u32(&me->online, 1U);

    cpu_idle_loop();
}

void smp_start_secondaries(void)
{
    if (this_cpu() != &cpus[0])
        panic("smp_start_secondaries called on a non-BSP");

    if (CONFIG_SMP_CPUS > 1U)
        arch_ap_prepare();

    for (uint32_t cpu_index = 1; cpu_index < CONFIG_SMP_CPUS; cpu_index++) {
        console_printf("smp: starting cpu %u\n", cpu_index);
        arch_ap_start(cpu_index, ap_stack_top(cpu_index));
        if (!wait_u32_at_least(&cpus[cpu_index].online, 1U,
                               AP_ONLINE_TIMEOUT_MS))
            panic("cpu %u did not come online", cpu_index);
    }

    {
        uint32_t expected = CONFIG_SMP_CPUS;

        console_printf("smp: online=%u/%u\n", expected, expected);
    }
}
