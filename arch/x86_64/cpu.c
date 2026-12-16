#include "cpu.h"

#include "ap_boot.h"
#include "kt/atomic.h"
#include "console.h"
#include "lapic.h"
#include "panic.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/time.h"
#include "kt/timer.h"
#include "trap.h"
#include "wait.h"

KT_STATIC_ASSERT(offsetof(struct kt_cpu, self) == 0,
               "this_cpu() expects self at GS:0");

struct host_cpu host_cpus[KT_MAX_CPUS];

#define AP_STACK_SIZE 16384U
#define AP_ONLINE_TIMEOUT_MS 1000U

static uint32_t ap_scheduler_enabled;

/*
 * AP 使用槽位 1..KT_CONFIG_SMP_CPUS-1；槽位 0 不使用，因为 BSP
 * 仍运行在启动栈上。目前 BSP 的栈就是 CPU0 的每核栈；
 * 任务栈将在阶段 2 引入。
 */
static uint8_t ap_stacks[KT_CONFIG_SMP_CPUS][AP_STACK_SIZE] KT_ALIGNED(16);

static uintptr_t ap_stack_bottom(uint32_t cpu_index)
{
    return (uintptr_t)&ap_stacks[cpu_index][0];
}

static uintptr_t ap_stack_top(uint32_t cpu_index)
{
    return (uintptr_t)&ap_stacks[cpu_index][AP_STACK_SIZE];
}

void smp_set_ap_scheduler(bool enable)
{
    kt_atomic_store_release_u32(&ap_scheduler_enabled, enable ? 1U : 0U);
}

static bool ap_scheduler_should_start(void)
{
    return kt_atomic_load_acquire_u32(&ap_scheduler_enabled) != 0U;
}

void cpu_init_local(uint32_t cpu_index)
{
    struct kt_cpu *me;
    struct host_cpu *hme;

    me = kt_sched_cpu_bind(cpu_index);
    hme = &host_cpus[cpu_index];
    arch_set_gs_base((uintptr_t)me);

    if (this_cpu() != me)
        panic("cpu %u: GS base self-check failed", cpu_index);

    kt_atomic_store_release_u32(&hme->self_ok, 1U);
}

void cpu_init_bsp(void)
{
    struct kt_cpu *me = this_cpu();
    struct host_cpu *hme = host_this_cpu();

    if (me != &kt_cpus[0])
        panic("cpu_init_bsp called on a non-BSP GS");

    lapic_init();
    hme->apic_id = lapic_id();

    /*
     * 时间模块通过时间端口探测 TSC，并按需标定周期定时器硬件。PIT 是
     * 全局资源，因此这些初始化都在 AP 启动前于 BSP 上完成。
     */
    kt_time_init_bsp();

    console_printf("cpu %u: online apic_id=%u\n", me->cpu_index, hme->apic_id);

    kt_sched_cpu_set_online(me->cpu_index, true);
}

KT_NORETURN void cpu_idle_loop(void)
{
    for (;;) {
        kt_atomic_fetch_add_u32(&host_this_cpu()->idle_count, 1U);
        if (kt_sched_balance_idle()) {
            kt_sched_schedule();
            continue;
        }
        arch_irq_enable_and_halt();
    }
}

KT_NORETURN void cpu_ap_entry(uint32_t cpu_index)
{
    struct host_cpu *hme;

    if (cpu_index == 0U || cpu_index >= KT_CONFIG_SMP_CPUS)
        panic("invalid AP cpu index %u", cpu_index);

    /* 先设置 GS 基址，再加载共享 IDT，最后初始化本核 LAPIC。 */
    cpu_init_local(cpu_index);
    idt_load();
    lapic_init();

    hme = host_this_cpu();
    hme->apic_id = lapic_id();
    console_printf("cpu %u: online apic_id=%u\n", cpu_index, hme->apic_id);

    if (ap_scheduler_should_start()) {
        struct kt_task *idle = kt_task_init_ap_idle(cpu_index,
                                              ap_stack_bottom(cpu_index),
                                              ap_stack_top(cpu_index));
        kt_sched_init(idle);
        kt_timer_start();
    }

    kt_sched_cpu_set_online(cpu_index, true);
    cpu_idle_loop();
}

void smp_start_secondaries(void)
{
    if (this_cpu() != &kt_cpus[0])
        panic("smp_start_secondaries called on a non-BSP");

    if (KT_CONFIG_SMP_CPUS > 1U)
        arch_ap_prepare();

    for (uint32_t cpu_index = 1; cpu_index < KT_CONFIG_SMP_CPUS; cpu_index++) {
        console_printf("smp: starting cpu %u\n", cpu_index);
        arch_ap_start(cpu_index, ap_stack_top(cpu_index));
        if (!wait_u32_at_least(&kt_cpus[cpu_index].online, 1U,
                               AP_ONLINE_TIMEOUT_MS))
            panic("cpu %u did not come online", cpu_index);
    }

    {
        uint32_t expected = KT_CONFIG_SMP_CPUS;

        console_printf("smp: online=%u/%u\n", expected, expected);
    }
}
