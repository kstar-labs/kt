#include "cpu.h"

#include "ap_boot.h"
#include "atomic.h"
#include "console.h"
#include "hrtimer.h"
#include "lapic.h"
#include "panic.h"
#include "sched.h"
#include "task.h"
#include "time.h"
#include "timer.h"
#include "trap.h"
#include "wait.h"

STATIC_ASSERT(offsetof(struct cpu, self) == 0,
               "this_cpu() expects self at GS:0");

struct host_cpu host_cpus[MAX_CPUS];

#define AP_STACK_SIZE 16384U
#define AP_ONLINE_TIMEOUT_MS 1000U

static uint32_t ap_scheduler_enabled;

/*
 * AP 使用槽位 1..CONFIG_SMP_CPUS-1；槽位 0 不使用，因为 BSP
 * 仍运行在启动栈上。目前 BSP 的栈就是 CPU0 的每核栈；
 * 任务栈将在阶段 2 引入。
 */
static uint8_t ap_stacks[CONFIG_SMP_CPUS][AP_STACK_SIZE] ALIGNED(16);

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
    atomic_store_release_u32(&ap_scheduler_enabled, enable ? 1U : 0U);
}

static bool ap_scheduler_should_start(void)
{
    return atomic_load_acquire_u32(&ap_scheduler_enabled) != 0U;
}

void cpu_init_local(uint32_t cpu_index)
{
    struct cpu *me;
    struct host_cpu *hme;

    if (cpu_index >= MAX_CPUS)
        panic("cpu index %u out of range", cpu_index);

    me = &cpus[cpu_index];
    hme = &host_cpus[cpu_index];
    me->self = me;
    me->cpu_index = cpu_index;
    arch_set_gs_base((uintptr_t)me);

    if (this_cpu() != me)
        panic("cpu %u: GS base self-check failed", cpu_index);

    atomic_store_release_u32(&hme->self_ok, 1U);
}

void cpu_init_bsp(void)
{
    struct cpu *me = this_cpu();
    struct host_cpu *hme = host_this_cpu();

    if (me != &cpus[0])
        panic("cpu_init_bsp called on a non-BSP GS");

    lapic_init();
    hme->apic_id = lapic_id();

    /*
     * 在 LAPIC 定时器之前标定 TSC。PIT 是全局资源，因此两次
     * 标定都在 AP 启动前于 BSP 上各做一次。
     */
    time_init_bsp();

    /*
     * TSC-deadline one-shot 模式使用绝对 TSC，不需要标定 LAPIC
     * 计数器。周期模式回退路径仍需保持已标定状态。
     */
    if (!hrtimer_available())
        lapic_timer_calibrate(TIMER_TICK_HZ);

    console_printf("cpu %u: online apic_id=%u\n", me->cpu_index, hme->apic_id);

    atomic_store_release_u32(&me->online, 1U);
}

NORETURN void cpu_idle_loop(void)
{
    for (;;) {
        atomic_fetch_add_u32(&host_this_cpu()->idle_count, 1U);
        if (sched_balance_idle()) {
            sched_schedule();
            continue;
        }
        arch_irq_enable_and_halt();
    }
}

NORETURN void cpu_ap_entry(uint32_t cpu_index)
{
    struct cpu *me;
    struct host_cpu *hme;

    if (cpu_index == 0U || cpu_index >= CONFIG_SMP_CPUS)
        panic("invalid AP cpu index %u", cpu_index);

    /* 先设置 GS 基址，再加载共享 IDT，最后初始化本核 LAPIC。 */
    cpu_init_local(cpu_index);
    idt_load();
    lapic_init();

    me = this_cpu();
    hme = host_this_cpu();
    hme->apic_id = lapic_id();
    console_printf("cpu %u: online apic_id=%u\n", me->cpu_index, hme->apic_id);

    if (ap_scheduler_should_start()) {
        struct task *idle = task_init_ap_idle(cpu_index,
                                              ap_stack_bottom(cpu_index),
                                              ap_stack_top(cpu_index));
        sched_init(idle);
        timer_start();
    }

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
