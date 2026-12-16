#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "trap.h"
#include "wait.h"

#define SELFTEST_TIMEOUT_MS 1000U

void selftest_phase1a(void)
{
    struct kt_cpu *bsp = this_cpu();
    struct host_cpu *hbsp = host_cpu_of(bsp);

    if (bsp != &kt_cpus[0])
        panic("selftest must run on the BSP");

    /* 每个 CPU 都必须已发布各自的 per-CPU 块。 */
    for (uint32_t i = 0; i < KT_CONFIG_SMP_CPUS; i++) {
        if (kt_atomic_load_acquire_u32(&kt_cpus[i].online) != 1U)
            panic("cpu %u is not online", i);
        if (kt_atomic_load_acquire_u32(&host_cpus[i].self_ok) != 1U)
            panic("cpu %u failed its per-CPU self check", i);
    }
    console_write("TEST PASS: smp-online\n");
    console_write("TEST PASS: per-cpu\n");

    /* 在测试 IPI 投递之前，AP 必须已经进入 idle 循环。 */
    for (uint32_t i = 1; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!wait_u32_at_least(&host_cpus[i].idle_count, 1U,
                               SELFTEST_TIMEOUT_MS))
            panic("cpu %u did not enter idle", i);
    }

    /* 基本 IDT 测试：INT3 必须经由 trap frame 进入并返回。 */
    trap_breakpoint_test();
    if (kt_atomic_load_acquire_u32(&hbsp->breakpoint_count) != 1U)
        panic("breakpoint handler did not run");
    console_write("TEST PASS: interrupts\n");

    /*
     * BSP hlt 测试：在 IF=0 时发送一个固定 self-IPI，然后执行
     * STI;HLT。挂起的 IPI 必须唤醒该 CPU 并被计数。
     */
    {
        uint32_t target = kt_atomic_load_acquire_u32(&hbsp->ipi_count) + 1U;

        arch_irq_disable();
        lapic_send_ipi(hbsp->apic_id, (uint8_t)TRAP_VECTOR_IPI);
        arch_irq_enable_and_halt();
        if (!wait_u32_at_least(&hbsp->ipi_count, target, SELFTEST_TIMEOUT_MS))
            panic("cpu 0 self-IPI not received");
    }

    /* BSP -> AP 固定 IPI；每个 AP 都必须计数并返回 idle。 */
    for (uint32_t i = 1; i < KT_CONFIG_SMP_CPUS; i++) {
        uint32_t target =
            kt_atomic_load_acquire_u32(&host_cpus[i].ipi_count) + 1U;

        lapic_send_ipi(host_cpus[i].apic_id, (uint8_t)TRAP_VECTOR_IPI);
        if (!wait_u32_at_least(&host_cpus[i].ipi_count, target,
                               SELFTEST_TIMEOUT_MS))
            panic("cpu %u IPI not received", i);
    }
    for (uint32_t i = 1; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!wait_u32_at_least(&host_cpus[i].idle_count, 2U,
                               SELFTEST_TIMEOUT_MS))
            panic("cpu %u did not return to idle", i);
    }

    for (uint32_t i = 0; i < KT_CONFIG_SMP_CPUS; i++) {
        console_printf("ipi: cpu %u count=%u\n", i,
                       kt_atomic_load_acquire_u32(&host_cpus[i].ipi_count));
    }
    for (uint32_t i = 1; i < KT_CONFIG_SMP_CPUS; i++) {
        console_printf("idle: cpu %u entries=%u\n", i,
                       kt_atomic_load_acquire_u32(&host_cpus[i].idle_count));
    }

    console_write("TEST PASS: ipi\n");
    console_write("TEST PASS: idle\n");
}
