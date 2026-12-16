#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/sched_prio.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

#define RTW_H_PRIO          80U
#define RTW_TIMEOUT_TICKS   200U

struct rt_wake_ctx {
    kt_wait_queue_t gate_wq;
    kt_wait_queue_t done_wq;
    kt_wait_queue_t park_wq;
    struct kt_task *controller;
    struct kt_task *worker;
    struct kt_task *waker;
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
    if (kt_wait_queue_wait(&rtw_ctx.park_wq, rtw_never_ready, NULL, 0U))
        panic("rt-wake: parked condition became true");
    panic("rt-wake: parked task returned");
}

static bool rtw_worker_blocked(void)
{
    struct kt_cpu *cpu = this_cpu();
    uint64_t flags = arch_irq_save();
    bool blocked;

    kt_spin_lock(&cpu->rq_lock);
    blocked = rtw_ctx.worker->state == KT_TASK_STATE_BLOCKED;
    kt_spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);
    return blocked;
}

static void rtw_worker_entry(void *arg)
{
    (void)arg;
    if (this_cpu()->cpu_index != 0U)
        panic("rt-wake: worker on wrong cpu");
    if (!kt_wait_queue_wait(&rtw_ctx.gate_wq, rtw_flag_ready,
                         (void *)&rtw_ctx.gate_open, 0U))
        panic("rt-wake: worker gate wait returned false");

    /*
     * 这条写入是观察唤醒抢占的观测点：若 self-IPI 路径生效，
     * worker 记录的 tick 与 waker 发出信号的 tick 相同；
     * 若退化为 tick 驱动，则记录下一个 tick。
     */
    rtw_ctx.worker_run_tick =
        kt_timer_ticks_current();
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
    if (kt_sched_current()->sched.class != &kt_sched_class_fair)
        panic("rt-wake: waker is not fair");

    /*
     * 对齐到 tick 边界，使立即唤醒窗口不会包含周期性的 fair 调度点。
     * 非立即唤醒只能发生在下一个 tick，其 worker tick 也会不同。
     */
    start = kt_timer_ticks_current();
    while (kt_timer_ticks_current() == start)
        arch_cpu_relax();

    flags = arch_irq_save();
    signal_tick = kt_timer_ticks_current();
    rtw_ctx.signal_tick = signal_tick;
    kt_wait_queue_signal_one(&rtw_ctx.gate_wq, rtw_set_flag,
                          (void *)&rtw_ctx.gate_open);
    arch_irq_restore(flags);

    while (rtw_ctx.worker_ran == 0U &&
           kt_timer_ticks_current() - signal_tick <
               5U)
        arch_cpu_relax();

    rtw_ctx.done = 1U;
    kt_wait_queue_signal_one(&rtw_ctx.done_wq, rtw_set_flag,
                          (void *)&rtw_ctx.done);
    rtw_park();
}

static void rtw_controller_entry(void *arg)
{
    struct rt_wake_ctx *ctx = &rtw_ctx;
    struct kt_task *controller = kt_sched_current();

    (void)arg;
    if (this_cpu()->cpu_index != 0U || controller != ctx->controller)
        panic("rt-wake: controller on wrong cpu/task");

    kt_wait_queue_init(&ctx->gate_wq);
    kt_wait_queue_init(&ctx->done_wq);
    kt_wait_queue_init(&ctx->park_wq);

    ctx->worker = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, RTW_H_PRIO,
                                    rtw_worker_entry, NULL, "rtw-worker");
    ctx->waker = kt_task_create_on(0U, rtw_waker_entry, NULL, "rtw-waker");
    if (ctx->worker == NULL || ctx->waker == NULL)
        panic("rt-wake: task pool exhausted");

    /* 先让高优先级 worker 阻塞在 gate 上。 */
    kt_sched_enqueue(ctx->worker);
    kt_task_sleep_ticks(1U);
    if (!rtw_worker_blocked())
        panic("rt-wake: worker did not block before waker");

    /* fair waker 唤醒 worker 后继续运行。 */
    kt_sched_enqueue(ctx->waker);
    if (!kt_wait_queue_wait(&ctx->done_wq, rtw_flag_ready,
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

KT_NORETURN void selftest_rt_wake(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("rt-wake selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("rt-wake selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("rt-wake selftest: timer/IF setup is wrong");

    controller = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, KT_SCHED_RT_PRIO_MAX,
                                   rtw_controller_entry, NULL,
                                   "rt-wake-main");
    if (controller == NULL)
        panic("rt-wake selftest: task pool exhausted");
    rtw_ctx.controller = controller;
    kt_sched_enqueue(controller);
    kt_sched_schedule();
    cpu_idle_loop();
}
