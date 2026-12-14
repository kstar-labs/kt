#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "sched.h"
#include "sched_class.h"
#include "sched_prio.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"
#include "waitqueue.h"
#include "types.h"

#define RTW_H_PRIO          80U
#define RTW_TIMEOUT_TICKS   200U

struct rt_wake_ctx {
    wait_queue_t gate_wq;
    wait_queue_t done_wq;
    wait_queue_t park_wq;
    struct task *controller;
    struct task *worker;
    struct task *waker;
    volatile uint32_t gate_open;
    volatile uint32_t done;
    volatile uint32_t worker_ran;
    volatile uint32_t signal_tick;
    volatile uint32_t worker_run_tick;
    volatile uint32_t worker_cpu;
};

static struct rt_wake_ctx rtw_ctx;

static bool rtw_flag_ready(void *arg)
{
    volatile uint32_t *flag = arg;

    return *flag != 0U;
}

static void rtw_set_flag(void *arg)
{
    volatile uint32_t *flag = arg;

    *flag = 1U;
}

static bool rtw_never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void rtw_park(void)
{
    if (wait_queue_wait(&rtw_ctx.park_wq, rtw_never_ready, NULL, 0U))
        panic("rt-wake: parked condition became true");
    panic("rt-wake: parked task returned");
}

static bool rtw_worker_blocked(void)
{
    struct cpu *cpu = this_cpu();
    uint64_t flags = arch_irq_save();
    bool blocked;

    spin_lock(&cpu->rq_lock);
    blocked = rtw_ctx.worker->state == TASK_STATE_BLOCKED;
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);
    return blocked;
}

static void rtw_worker_entry(void *arg)
{
    (void)arg;
    if (this_cpu()->cpu_index != 0U)
        panic("rt-wake: worker on wrong cpu");
    if (!wait_queue_wait(&rtw_ctx.gate_wq, rtw_flag_ready,
                         (void *)&rtw_ctx.gate_open, 0U))
        panic("rt-wake: worker gate wait returned false");

    /*
     * This store is the observation point for wakeup preemption: if the
     * self-IPI path works, the worker records the same tick in which the
     * waker signaled it.  A tick-driven fallback records the next tick.
     */
    rtw_ctx.worker_run_tick =
        atomic_load_acquire_u32(&this_cpu()->timer_ticks);
    rtw_ctx.worker_cpu = this_cpu()->cpu_index;
    rtw_ctx.worker_ran = 1U;
    rtw_park();
}

static void rtw_waker_entry(void *arg)
{
    uint64_t flags;
    uint32_t start;
    uint32_t signal_tick;
    (void)arg;

    if (this_cpu()->cpu_index != 0U)
        panic("rt-wake: waker on wrong cpu");
    if (sched_current()->sched.class != &sched_class_fair)
        panic("rt-wake: waker is not fair");

    /*
     * Align to a tick boundary so the immediate-wake window cannot contain
     * the periodic fair scheduling point.  A non-immediate wake will only
     * happen at the next tick and its worker tick will differ.
     */
    start = atomic_load_acquire_u32(&this_cpu()->timer_ticks);
    while (atomic_load_acquire_u32(&this_cpu()->timer_ticks) == start)
        arch_cpu_relax();

    flags = arch_irq_save();
    signal_tick = atomic_load_acquire_u32(&this_cpu()->timer_ticks);
    rtw_ctx.signal_tick = signal_tick;
    wait_queue_signal_one(&rtw_ctx.gate_wq, rtw_set_flag,
                          (void *)&rtw_ctx.gate_open);
    arch_irq_restore(flags);

    while (rtw_ctx.worker_ran == 0U &&
           atomic_load_acquire_u32(&this_cpu()->timer_ticks) - signal_tick <
               5U)
        arch_cpu_relax();

    rtw_ctx.done = 1U;
    wait_queue_signal_one(&rtw_ctx.done_wq, rtw_set_flag,
                          (void *)&rtw_ctx.done);
    rtw_park();
}

static void rtw_controller_entry(void *arg)
{
    struct rt_wake_ctx *ctx = &rtw_ctx;
    struct task *controller = sched_current();

    (void)arg;
    if (this_cpu()->cpu_index != 0U || controller != ctx->controller)
        panic("rt-wake: controller on wrong cpu/task");

    wait_queue_init(&ctx->gate_wq);
    wait_queue_init(&ctx->done_wq);
    wait_queue_init(&ctx->park_wq);

    ctx->worker = task_create_rt_on(0U, TASK_SCHED_FIFO, RTW_H_PRIO,
                                    rtw_worker_entry, NULL, "rtw-worker");
    ctx->waker = task_create_on(0U, rtw_waker_entry, NULL, "rtw-waker");
    if (ctx->worker == NULL || ctx->waker == NULL)
        panic("rt-wake: task pool exhausted");

    /* Let the high-priority worker block on the gate first. */
    sched_enqueue(ctx->worker);
    task_sleep_ticks(1U);
    if (!rtw_worker_blocked())
        panic("rt-wake: worker did not block before waker");

    /* The fair waker signals the worker and then keeps running. */
    sched_enqueue(ctx->waker);
    if (!wait_queue_wait(&ctx->done_wq, rtw_flag_ready,
                         (void *)&ctx->done, RTW_TIMEOUT_TICKS))
        panic("rt-wake: timeout waiting for waker");

    if (ctx->worker_ran == 0U || ctx->worker_cpu != 0U)
        panic("rt-wake: worker never ran");
    if (ctx->signal_tick != ctx->worker_run_tick)
        panic("rt-wake: RT wake was delayed to next tick "
              "signal=%u worker=%u",
              ctx->signal_tick, ctx->worker_run_tick);

    console_printf("rt-wake: signal_tick=%u worker_tick=%u worker_cpu=%u\n",
                   ctx->signal_tick, ctx->worker_run_tick, ctx->worker_cpu);
    console_write("TEST PASS: rt-wakeup-preempt\n");
    console_write("TEST PASS: rt-wake\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_rt_wake(void)
{
    struct task *controller;

    if (CONFIG_SMP_CPUS != 1U)
        panic("rt-wake selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("rt-wake selftest requires a quiescent setup");

    task_init_boot();
    sched_init(&task_boot);
    timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("rt-wake selftest: timer/IF setup is wrong");

    controller = task_create_rt_on(0U, TASK_SCHED_FIFO, SCHED_RT_PRIO_MAX,
                                   rtw_controller_entry, NULL,
                                   "rt-wake-main");
    if (controller == NULL)
        panic("rt-wake selftest: task pool exhausted");
    rtw_ctx.controller = controller;
    sched_enqueue(controller);
    sched_schedule();
    cpu_idle_loop();
}
