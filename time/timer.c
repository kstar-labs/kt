#include "timer.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "hrtimer.h"
#include "lapic.h"
#include "latency.h"
#include "panic.h"
#include "sched.h"
#include "task.h"
#include "time.h"
#include "trap.h"
#include "types.h"

/*
 * 每 CPU 定时器启动。
 *
 * 当 TSC 已完成标定且 CPUID 报告支持 TSC-deadline 时，LAPIC 以 one-shot
 * 模式运行，下一次事件取 min(下一个 1 kHz tick, 最早的高精度任务
 * deadline)。否则保留原来的周期 1 kHz 定时器；此时高精度任务的睡眠时间
 * 会向上取整到 tick。
 */
void timer_start(void)
{
    struct cpu *cpu = this_cpu();
    struct host_cpu *hcpu = host_this_cpu();
    bool oneshot;

    if (cpu->current == NULL || cpu->idle_task == NULL)
        panic("timer_start: scheduler is not initialized");
    if (arch_irq_enabled())
        panic("timer_start: interrupts must be disabled");

    oneshot = hrtimer_available();
    hcpu->timer_oneshot = oneshot ? 1U : 0U;

    if (oneshot) {
        hcpu->timer_next_tick_ns = time_now_ns() + TIMER_TICK_PERIOD_NS;
        hcpu->timer_armed_deadline_ns = hcpu->timer_next_tick_ns;
        lapic_timer_start_oneshot((uint8_t)TRAP_VECTOR_TIMER);
        lapic_timer_arm_tsc(time_ns_to_tsc(hcpu->timer_next_tick_ns));
    } else {
        hcpu->timer_next_tick_ns = 0U;
        hcpu->timer_armed_deadline_ns = 0U;
        lapic_timer_start((uint8_t)TRAP_VECTOR_TIMER, TIMER_TICK_HZ);
    }

    if (cpu->cpu_index == 0U) {
        console_printf("timer: mode=%s\n",
                       oneshot ? "tsc-deadline" : "periodic");
    }
}

bool timer_oneshot_enabled(void)
{
    return host_this_cpu()->timer_oneshot != 0U;
}

/*
 * 调用时需持有本地 rq_lock 且 IF=0。读取 hrtimer 队列需要该锁；
 * 配置本地 LAPIC 定时器只要求中断已关闭。
 */
void timer_rearm_locked(void)
{
    struct cpu *cpu = this_cpu();
    struct host_cpu *hcpu = host_this_cpu();
    uint64_t now;
    uint64_t next;
    uint64_t hi;

    if (hcpu->timer_oneshot == 0U)
        return;

    now = time_now_ns();
    next = hcpu->timer_next_tick_ns;
    if (next == 0U)
        next = now + TIMER_TICK_PERIOD_NS;

    hi = hrtimer_next_deadline_ns_locked(cpu);
    if (hi != 0U && hi < next)
        next = hi;

    /* 绝不写入已经过期的绝对 deadline。 */
    if (next <= now)
        next = now + 1000ULL;

    hcpu->timer_armed_deadline_ns = next;
    lapic_timer_arm_tsc(time_ns_to_tsc(next));
}

/*
 * timer ISR 入口。由 trap_handle 在 IF=0 下调用，且从不调用调度器；
 * 它负责记录到期的 tick、让 hrtimer 睡眠任务到期，并且只在 sched_tick()
 * 或某次唤醒事件提出要求时置位 need_resched。
 */
void timer_interrupt(void)
{
    struct cpu *cpu = this_cpu();
    struct host_cpu *hcpu = host_this_cpu();
    uint64_t isr_now_ns = time_now_ns();
    bool tick_due = false;

    if (hcpu->timer_oneshot == 0U) {
        tick_due = true;
    } else {
        if (hcpu->timer_next_tick_ns == 0U)
            hcpu->timer_next_tick_ns = isr_now_ns + TIMER_TICK_PERIOD_NS;
        tick_due = isr_now_ns >= hcpu->timer_next_tick_ns;
    }

    if (tick_due) {
        if (hcpu->timer_oneshot != 0U) {
            hcpu->timer_next_tick_ns += TIMER_TICK_PERIOD_NS;
            /* 长时间关中断后：不要补跑一串错过的 tick。 */
            if (isr_now_ns >= hcpu->timer_next_tick_ns)
                hcpu->timer_next_tick_ns = isr_now_ns + TIMER_TICK_PERIOD_NS;
        }

        atomic_fetch_add_u32(&cpu->timer_ticks, 1U);
        latency_tick(isr_now_ns);
        task_sleep_tick(); /* 让 tick 超时的睡眠任务到期；不调度 */
        if (sched_tick())  /* 调度类记账；不调度 */
            atomic_store_release_u32(&cpu->need_resched, 1U);
    }

    if (hcpu->timer_oneshot != 0U) {
        uint64_t flags = arch_irq_save();

        /*
         * 在持有本地 rq_lock 时让高精度睡眠任务到期。唤醒任务会通过
         * sched_wake_locked() 设置 need_resched。
         */
        spin_lock(&cpu->rq_lock);
        hrtimer_expire_locked(cpu, isr_now_ns);
        timer_rearm_locked();
        spin_unlock(&cpu->rq_lock);
        arch_irq_restore(flags);
    }
}
