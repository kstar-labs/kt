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
 * Per-CPU timer start.
 *
 * When the TSC is calibrated and CPUID advertises TSC-deadline, the LAPIC
 * runs in one-shot mode and the next event is min(next 1 kHz tick, earliest
 * high-res task deadline).  Otherwise it keeps the original periodic 1 kHz
 * timer; high-res task sleeps then round up to ticks.
 */
void timer_start(void)
{
    struct cpu *cpu = this_cpu();
    bool oneshot;

    if (cpu->current == NULL || cpu->idle_task == NULL)
        panic("timer_start: scheduler is not initialized");
    if (arch_irq_enabled())
        panic("timer_start: interrupts must be disabled");

    oneshot = hrtimer_available();
    cpu->timer_oneshot = oneshot ? 1U : 0U;

    if (oneshot) {
        cpu->timer_next_tick_ns = time_now_ns() + TIMER_TICK_PERIOD_NS;
        cpu->timer_armed_deadline_ns = cpu->timer_next_tick_ns;
        lapic_timer_start_oneshot((uint8_t)TRAP_VECTOR_TIMER);
        lapic_timer_arm_tsc(time_ns_to_tsc(cpu->timer_next_tick_ns));
    } else {
        cpu->timer_next_tick_ns = 0U;
        cpu->timer_armed_deadline_ns = 0U;
        lapic_timer_start((uint8_t)TRAP_VECTOR_TIMER, TIMER_TICK_HZ);
    }

    if (cpu->cpu_index == 0U) {
        console_printf("timer: mode=%s\n",
                       oneshot ? "tsc-deadline" : "periodic");
    }
}

bool timer_oneshot_enabled(void)
{
    return this_cpu()->timer_oneshot != 0U;
}

/*
 * Called with the local rq_lock held and IF=0.  Reading the hrtimer queue
 * requires that lock; programming the local LAPIC timer requires only that
 * interrupts are disabled.
 */
void timer_rearm_locked(void)
{
    struct cpu *cpu = this_cpu();
    uint64_t now;
    uint64_t next;
    uint64_t hi;

    if (cpu->timer_oneshot == 0U)
        return;

    now = time_now_ns();
    next = cpu->timer_next_tick_ns;
    if (next == 0U)
        next = now + TIMER_TICK_PERIOD_NS;

    hi = hrtimer_next_deadline_ns_locked(cpu);
    if (hi != 0U && hi < next)
        next = hi;

    /* Never write an already-expired absolute deadline. */
    if (next <= now)
        next = now + 1000ULL;

    cpu->timer_armed_deadline_ns = next;
    lapic_timer_arm_tsc(time_ns_to_tsc(next));
}

/*
 * Timer ISR entry.  It is called with IF=0 from trap_handle and never calls
 * the scheduler; it accounts a due tick, expires hrtimer sleepers, and raises
 * need_resched only when sched_tick()/a wake event asks for it.
 */
void timer_interrupt(void)
{
    struct cpu *cpu = this_cpu();
    uint64_t isr_now_ns = time_now_ns();
    bool tick_due = false;

    if (cpu->timer_oneshot == 0U) {
        tick_due = true;
    } else {
        if (cpu->timer_next_tick_ns == 0U)
            cpu->timer_next_tick_ns = isr_now_ns + TIMER_TICK_PERIOD_NS;
        tick_due = isr_now_ns >= cpu->timer_next_tick_ns;
    }

    if (tick_due) {
        if (cpu->timer_oneshot != 0U) {
            cpu->timer_next_tick_ns += TIMER_TICK_PERIOD_NS;
            /* Long IRQ-off: do not replay a burst of missed ticks. */
            if (isr_now_ns >= cpu->timer_next_tick_ns)
                cpu->timer_next_tick_ns = isr_now_ns + TIMER_TICK_PERIOD_NS;
        }

        atomic_fetch_add_u32(&cpu->timer_ticks, 1U);
        latency_tick(isr_now_ns);
        task_sleep_tick(); /* expire tick-timeout sleepers; no schedule */
        if (sched_tick())  /* class accounting; no schedule */
            atomic_store_release_u32(&cpu->need_resched, 1U);
    }

    if (cpu->timer_oneshot != 0U) {
        uint64_t flags = arch_irq_save();

        /*
         * Expire high-res sleepers with the local rq_lock held.  Waking a
         * task sets need_resched through sched_wake_locked().
         */
        spin_lock(&cpu->rq_lock);
        hrtimer_expire_locked(cpu, isr_now_ns);
        timer_rearm_locked();
        spin_unlock(&cpu->rq_lock);
        arch_irq_restore(flags);
    }
}
