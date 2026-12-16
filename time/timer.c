#include "kt/timer.h"

#include "kt/atomic.h"
#include "console.h"
#include "kt/hrtimer.h"
#include "kt/kernel_cpu.h"
#include "kt/kernel_port.h"
#include "latency.h"
#include "panic.h"
#include "kt/sched.h"
#include "kt/time.h"
#include "time_internal.h"
#include "kt/time_port.h"
#include "kt/types.h"

uint32_t kt_timer_ticks_current(void)
{
    return kt_atomic_load_acquire_u32(&time_this_cpu()->timer_ticks);
}

uint32_t kt_timer_ticks_of(uint32_t cpu_index)
{
    if (cpu_index >= KT_MAX_CPUS)
        panic("timer_ticks_of: invalid cpu %u", cpu_index);
    return kt_atomic_load_acquire_u32(&time_cpu_of(cpu_index)->timer_ticks);
}

/*
 * 每 CPU 定时器启动。
 *
 * 当高精度时钟和 one-shot 定时器能力都可用时，硬件定时器以 one-shot 模式
 * 运行，下一次事件取 min(下一个 1 kHz tick, 最早的高精度任务 deadline)。
 * 否则保留周期 1 kHz 定时器；此时高精度任务的睡眠时间会向上取整到 tick。
 * 每 CPU 的时间模块状态（tick 计数、hrtimer 队列和虚拟定时器）在这里初始化。
 */
void kt_timer_start(void)
{
    struct kt_cpu *cpu = kt_port_this_cpu();
    struct time_cpu *tc = time_this_cpu();
    bool oneshot;

    if (cpu->current == NULL || cpu->idle_task == NULL)
        panic("timer_start: scheduler is not initialized");
    if (kt_port_irq_enabled())
        panic("timer_start: interrupts must be disabled");

    oneshot = kt_hrtimer_available();
    kt_atomic_store_release_u32(&tc->timer_ticks, 0U);
    tc->timer_oneshot = oneshot ? 1U : 0U;
    tc->timer_next_tick_ns = 0U;
    tc->timer_armed_deadline_ns = 0U;
    kt_list_init(&tc->hrtimerq);

    if (oneshot) {
        tc->timer_next_tick_ns = kt_time_now_ns() + KT_TIMER_TICK_PERIOD_NS;
        tc->timer_armed_deadline_ns = tc->timer_next_tick_ns;
        kt_port_timer_start_oneshot();
        kt_port_timer_arm_ns(tc->timer_next_tick_ns);
    } else {
        kt_port_timer_start_periodic(KT_TIMER_TICK_HZ);
    }

    if (cpu->cpu_index == 0U) {
        console_printf("timer: mode=%s\n",
                       oneshot ? "tsc-deadline" : "periodic");
    }
}

bool kt_timer_oneshot_enabled(void)
{
    return time_this_cpu()->timer_oneshot != 0U;
}

/*
 * 调用时需持有本地 rq_lock 且 IF=0。读取 hrtimer 队列需要该锁；
 * 配置定时器硬件只要求中断已关闭。
 */
void kt_timer_rearm_locked(void)
{
    struct kt_cpu *cpu = kt_port_this_cpu();
    struct time_cpu *tc = time_this_cpu();
    uint64_t now;
    uint64_t next;
    uint64_t hi;

    if (tc->timer_oneshot == 0U)
        return;

    now = kt_time_now_ns();
    next = tc->timer_next_tick_ns;
    if (next == 0U)
        next = now + KT_TIMER_TICK_PERIOD_NS;

    hi = kt_hrtimer_next_deadline_ns_locked(cpu);
    if (hi != 0U && hi < next)
        next = hi;

    /* 绝不写入已经过期的绝对 deadline。 */
    if (next <= now)
        next = now + 1000ULL;

    tc->timer_armed_deadline_ns = next;
    kt_port_timer_arm_ns(next);
}

/*
 * 时间模块的定时器 ISR 逻辑。由时间端口在 IF=0 下调用，且从不调用调度器；
 * 它负责记录到期的 tick、让 hrtimer 睡眠任务到期，并在需要时请求重调度。
 */
void kt_timer_interrupt(void)
{
    struct kt_cpu *cpu = kt_port_this_cpu();
    struct time_cpu *tc = time_this_cpu();
    uint64_t isr_now_ns = kt_time_now_ns();
    bool tick_due = false;

    if (tc->timer_oneshot == 0U) {
        tick_due = true;
    } else {
        if (tc->timer_next_tick_ns == 0U)
            tc->timer_next_tick_ns = isr_now_ns + KT_TIMER_TICK_PERIOD_NS;
        tick_due = isr_now_ns >= tc->timer_next_tick_ns;
    }

    if (tick_due) {
        if (tc->timer_oneshot != 0U) {
            tc->timer_next_tick_ns += KT_TIMER_TICK_PERIOD_NS;
            /* 长时间关中断后：不要补跑一串错过的 tick。 */
            if (isr_now_ns >= tc->timer_next_tick_ns)
                tc->timer_next_tick_ns = isr_now_ns + KT_TIMER_TICK_PERIOD_NS;
        }

        kt_atomic_fetch_add_u32(&tc->timer_ticks, 1U);
        latency_tick(isr_now_ns);
        kt_sched_tick_event(); /* tick/timeout/调度类记账；不调度 */
    }

    if (tc->timer_oneshot != 0U) {
        uint64_t flags = kt_port_irq_save();

        /*
         * 在持有本地 rq_lock 时让高精度睡眠任务到期。唤醒任务会通过
         * kt_sched_wake_locked() 设置 need_resched。
         */
        kt_spin_lock(&cpu->rq_lock);
        kt_hrtimer_expire_locked(cpu, isr_now_ns);
        kt_timer_rearm_locked();
        kt_spin_unlock(&cpu->rq_lock);
        kt_port_irq_restore(flags);
    }
}
