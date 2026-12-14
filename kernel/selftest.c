#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "trap.h"
#include "wait.h"

#define SELFTEST_TIMEOUT_MS 1000U

void selftest_phase1a(void)
{
    struct cpu *bsp = this_cpu();

    if (bsp != &cpus[0])
        panic("selftest must run on the BSP");

    /* Every CPU must have published its own per-CPU block. */
    for (uint32_t i = 0; i < CONFIG_SMP_CPUS; i++) {
        if (atomic_load_acquire_u32(&cpus[i].online) != 1U)
            panic("cpu %u is not online", i);
        if (atomic_load_acquire_u32(&cpus[i].self_ok) != 1U)
            panic("cpu %u failed its per-CPU self check", i);
    }
    console_write("TEST PASS: smp-online\n");
    console_write("TEST PASS: per-cpu\n");

    /* APs must have reached the idle loop before IPI delivery is tested. */
    for (uint32_t i = 1; i < CONFIG_SMP_CPUS; i++) {
        if (!wait_u32_at_least(&cpus[i].idle_count, 1U,
                               SELFTEST_TIMEOUT_MS))
            panic("cpu %u did not enter idle", i);
    }

    /* Basic IDT test: INT3 must enter and return through the trap frame. */
    trap_breakpoint_test();
    if (atomic_load_acquire_u32(&bsp->breakpoint_count) != 1U)
        panic("breakpoint handler did not run");
    console_write("TEST PASS: interrupts\n");

    /*
     * BSP hlt test: with IF=0, send a fixed self-IPI, then execute
     * STI;HLT.  The pending IPI must wake the CPU and be counted.
     */
    {
        uint32_t target = atomic_load_acquire_u32(&bsp->ipi_count) + 1U;

        arch_irq_disable();
        lapic_send_ipi(bsp->apic_id, (uint8_t)TRAP_VECTOR_IPI);
        arch_irq_enable_and_halt();
        if (!wait_u32_at_least(&bsp->ipi_count, target, SELFTEST_TIMEOUT_MS))
            panic("cpu 0 self-IPI not received");
    }

    /* BSP -> AP fixed IPIs; each AP must count and return to idle. */
    for (uint32_t i = 1; i < CONFIG_SMP_CPUS; i++) {
        uint32_t target =
            atomic_load_acquire_u32(&cpus[i].ipi_count) + 1U;

        lapic_send_ipi(cpus[i].apic_id, (uint8_t)TRAP_VECTOR_IPI);
        if (!wait_u32_at_least(&cpus[i].ipi_count, target,
                               SELFTEST_TIMEOUT_MS))
            panic("cpu %u IPI not received", i);
    }
    for (uint32_t i = 1; i < CONFIG_SMP_CPUS; i++) {
        if (!wait_u32_at_least(&cpus[i].idle_count, 2U,
                               SELFTEST_TIMEOUT_MS))
            panic("cpu %u did not return to idle", i);
    }

    for (uint32_t i = 0; i < CONFIG_SMP_CPUS; i++) {
        console_printf("ipi: cpu %u count=%u\n", i,
                       atomic_load_acquire_u32(&cpus[i].ipi_count));
    }
    for (uint32_t i = 1; i < CONFIG_SMP_CPUS; i++) {
        console_printf("idle: cpu %u entries=%u\n", i,
                       atomic_load_acquire_u32(&cpus[i].idle_count));
    }

    console_write("TEST PASS: ipi\n");
    console_write("TEST PASS: idle\n");
}
