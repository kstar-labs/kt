#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "kt/hrtimer.h"
#include "lapic.h"
#include "kt/list.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/sched_prio.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/time.h"
#include "kt/timer.h"
#include "kt/types.h"

/*
 * 补充审查覆盖：TSC 时间基准与高精度定时器路径：
 *   - ns 与 TSC 之间的转换及单调性；
 *   - 三个基于绝对时间的 hrtimer 睡眠按 deadline 顺序到期，且从不提前；
 *   - 已启动的高精度睡眠可被外部唤醒取消，随后任务能立即重新安排一次
 *     睡眠；
 *   - 已经到期或立即返回的睡眠不会启动 hrtimer。
 */
#define RV_GROUP 3U
#define RV_WAIT_TICKS 150U
#define RV_SLEEP_WAIT_MS 500ULL
#define RV_RESLEEP_MS 5ULL
#define RV_ORDER_BASE_MS 100ULL
#define RV_ORDER_A_MS 100ULL
#define RV_ORDER_B_MS 300ULL
#define RV_ORDER_C_MS 200ULL
#define RV_ORDER_END_MS 400ULL
#define RV_NS_PER_MS 1000000ULL

struct rv_ctx;

struct rv_arg {
    struct rv_ctx *ctx;
    uint32_t index;
    uint64_t deadline_ns;
};

struct rv_ctx {
    struct kt_task *controller;
    struct rv_arg args[RV_GROUP];
    uint32_t order_seq;
    uint32_t order[RV_GROUP];
    uint32_t early;
    uint32_t cancel_early_ok;
    uint32_t cancel_second_ok;
    uint32_t cancel_done;
};

static struct rv_ctx rv;

static void rv_order_entry(void *arg)
{
    struct rv_arg *wa = arg;
    struct rv_ctx *ctx = wa->ctx;
    uint64_t now;
    uint32_t pos;

    if (this_cpu()->cpu_index != 0U)
        panic("review-timebase: order worker ran on cpu %u",
              this_cpu()->cpu_index);
    kt_task_sleep_until_ns(wa->deadline_ns);
    now = kt_time_now_ns();
    if (now < wa->deadline_ns)
        kt_atomic_store_release_u32(&ctx->early, 1U);
    pos = kt_atomic_fetch_add_u32(&ctx->order_seq, 1U);
    if (pos >= RV_GROUP)
        panic("review-timebase: order overflow %u", pos);
    ctx->order[pos] = wa->index;
    kt_task_exit(0);
}

static void rv_cancel_entry(void *arg)
{
    struct rv_arg *wa = arg;
    struct rv_ctx *ctx = wa->ctx;
    uint64_t first;
    uint64_t second_deadline;
    uint64_t second;

    if (this_cpu()->cpu_index != 0U)
        panic("review-timebase: cancel worker ran on cpu %u",
              this_cpu()->cpu_index);
    kt_task_sleep_until_ns(wa->deadline_ns);
    first = kt_time_now_ns();
    kt_atomic_store_release_u32(&ctx->cancel_early_ok,
                             first < wa->deadline_ns ? 1U : 0U);
    second_deadline = first + RV_RESLEEP_MS * RV_NS_PER_MS;
    kt_task_sleep_until_ns(second_deadline);
    second = kt_time_now_ns();
    kt_atomic_store_release_u32(&ctx->cancel_second_ok,
                             second >= second_deadline ? 1U : 0U);
    kt_atomic_store_release_u32(&ctx->cancel_done, 1U);
    kt_task_exit(0);
}

static struct kt_task *rv_spawn(struct rv_ctx *ctx, uint32_t index,
                             uint64_t deadline_ns,
                             void (*entry)(void *), const char *name)
{
    struct kt_task *task;

    if (index >= RV_GROUP)
        panic("review-timebase: invalid index %u", index);
    ctx->args[index].ctx = ctx;
    ctx->args[index].index = index;
    ctx->args[index].deadline_ns = deadline_ns;
    task = kt_task_create_on(0U, entry, &ctx->args[index], name);
    if (task == NULL)
        panic("review-timebase: task pool exhausted");
    kt_sched_enqueue(task);
    return task;
}

static void rv_join(struct kt_task *task, const char *what)
{
    int status = -1;

    if (!kt_task_join(task, &status) || status != 0)
        panic("review-timebase: %s join failed status=%d", what, status);
}

static bool rv_hrtimer_empty(void)
{
    uint64_t flags;
    bool empty;

    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[0].rq_lock);
    empty = kt_hrtimer_queue_empty(&kt_cpus[0]);
    kt_spin_unlock(&kt_cpus[0].rq_lock);
    arch_irq_restore(flags);
    return empty;
}

static bool rv_wait_hrtimer_armed(struct kt_task *task, uint32_t timeout_ticks)
{
    uint32_t start = kt_timer_ticks_of(0);

    for (;;) {
        uint64_t flags = arch_irq_save();
        bool armed;
        uint32_t now;

        kt_spin_lock(&kt_cpus[0].rq_lock);
        armed = task->state == KT_TASK_STATE_BLOCKED && !task->cpu.on_cpu &&
                task->timing.hrtimer_deadline_ns != 0U;
        kt_spin_unlock(&kt_cpus[0].rq_lock);
        arch_irq_restore(flags);

        if (armed)
            return true;
        now = kt_timer_ticks_of(0);
        if (kt_timer_tick_reached(now, start + timeout_ticks))
            return false;
        kt_task_sleep_ticks(1U);
    }
}

static void rv_check_time_conversions(struct rv_ctx *ctx)
{
    static const uint64_t values[] = {
        0ULL, 1ULL, 999ULL, 1000000ULL, 1000000000ULL,
        1234567890ULL, 5000000000ULL
    };
    uint64_t prev_tsc = 0U;
    uint64_t prev_ns = 0U;
    uint64_t hz = kt_time_counter_frequency();

    if (!kt_time_highres_available() || hz == 0U)
        panic("review-timebase: high-resolution TSC timebase unavailable");
    if (kt_time_counter_to_ns(0U) != 0U || kt_time_ns_to_counter(0U) != 0U)
        panic("review-timebase: zero conversion is not zero");
    if (kt_time_counter_to_ns(hz) != 1000000000ULL ||
        kt_time_ns_to_counter(1000000000ULL) != hz)
        panic("review-timebase: one-second conversion is wrong");

    for (uint32_t i = 0U; i < KT_ARRAY_SIZE(values); i++) {
        uint64_t ns = values[i];
        uint64_t tsc = kt_time_ns_to_counter(ns);
        uint64_t back = kt_time_counter_to_ns(tsc);

        if (back > ns)
            panic("review-timebase: conversion rounded up %llu -> %llu",
                  (unsigned long long)ns, (unsigned long long)back);
        if (ns - back > 2ULL)
            panic("review-timebase: conversion lost %llu ns",
                  (unsigned long long)(ns - back));
        if (i != 0U && (tsc < prev_tsc || back < prev_ns))
            panic("review-timebase: conversions not monotonic");
        prev_tsc = tsc;
        prev_ns = back;
    }
    (void)ctx;
    console_write("TEST PASS: review-time-conversions\n");
}

static void rv_check_monotonic(struct rv_ctx *ctx)
{
    uint64_t first = kt_time_now_ns();
    uint64_t second = first;

    for (uint32_t i = 0U; i < 1000000U && second == first; i++)
        second = kt_time_now_ns();
    if (second < first)
        panic("review-timebase: time_now_ns went backwards");
    if (second == first)
        panic("review-timebase: time_now_ns did not advance");
    {
        uint64_t tsc0 = kt_time_now_counter();
        uint64_t tsc1 = kt_time_now_counter();

        if (tsc1 < tsc0)
            panic("review-timebase: TSC went backwards");
    }
    (void)ctx;
    console_write("TEST PASS: review-time-monotonic\n");
}

static void rv_check_order_group(struct rv_ctx *ctx)
{
    struct kt_task *tasks[RV_GROUP];
    uint64_t base = kt_time_now_ns();

    ctx->order_seq = 0U;
    ctx->early = 0U;
    for (uint32_t i = 0U; i < RV_GROUP; i++)
        ctx->order[i] = 0xFFFFFFFFU;

    tasks[0] = rv_spawn(ctx, 0U, base + RV_ORDER_A_MS * RV_NS_PER_MS,
                        rv_order_entry, "rv-order-0");
    tasks[1] = rv_spawn(ctx, 1U, base + RV_ORDER_B_MS * RV_NS_PER_MS,
                        rv_order_entry, "rv-order-1");
    tasks[2] = rv_spawn(ctx, 2U, base + RV_ORDER_C_MS * RV_NS_PER_MS,
                        rv_order_entry, "rv-order-2");

    kt_task_sleep_until_ns(base + RV_ORDER_END_MS * RV_NS_PER_MS);
    for (uint32_t i = 0U; i < RV_GROUP; i++)
        rv_join(tasks[i], "order");

    if (ctx->order_seq != RV_GROUP)
        panic("review-timebase: order count=%u", ctx->order_seq);
    if (ctx->order[0] != 0U || ctx->order[1] != 2U ||
        ctx->order[2] != 1U)
        panic("review-timebase: order=%u,%u,%u expected=0,2,1",
              ctx->order[0], ctx->order[1], ctx->order[2]);
    if (kt_atomic_load_acquire_u32(&ctx->early) != 0U)
        panic("review-timebase: a hrtimer sleep returned early");
    if (!rv_hrtimer_empty())
        panic("review-timebase: hrtimer queue not empty after order");
    console_write("TEST PASS: review-hrtimer-order\n");
    console_write("TEST PASS: review-hrtimer-not-early\n");
}

static void rv_check_same_deadline_group(struct rv_ctx *ctx)
{
    struct kt_task *tasks[2];
    uint64_t base = kt_time_now_ns();
    uint64_t deadline = base + 50000000ULL;

    ctx->order_seq = 0U;
    ctx->early = 0U;
    for (uint32_t i = 0U; i < RV_GROUP; i++)
        ctx->order[i] = 0xFFFFFFFFU;

    tasks[0] = rv_spawn(ctx, 0U, deadline, rv_order_entry, "rv-same-0");
    tasks[1] = rv_spawn(ctx, 1U, deadline, rv_order_entry, "rv-same-1");
    kt_task_sleep_until_ns(base + 150000000ULL);
    rv_join(tasks[0], "same deadline 0");
    rv_join(tasks[1], "same deadline 1");

    if (ctx->order_seq != 2U)
        panic("review-timebase: same-deadline order count=%u",
              ctx->order_seq);
    if (!((ctx->order[0] == 0U && ctx->order[1] == 1U) ||
          (ctx->order[0] == 1U && ctx->order[1] == 0U)))
        panic("review-timebase: same-deadline order=%u,%u",
              ctx->order[0], ctx->order[1]);
    if (kt_atomic_load_acquire_u32(&ctx->early) != 0U)
        panic("review-timebase: same-deadline sleep was early");
    if (!rv_hrtimer_empty())
        panic("review-timebase: hrtimer queue not empty after same-deadline");
    console_write("TEST PASS: review-hrtimer-same-deadline\n");
}

static void rv_check_cancel_group(struct rv_ctx *ctx)
{
    struct kt_task *task;
    uint64_t deadline = kt_time_now_ns() + RV_SLEEP_WAIT_MS * RV_NS_PER_MS;
    uint64_t flags;

    ctx->cancel_early_ok = 0U;
    ctx->cancel_second_ok = 0U;
    ctx->cancel_done = 0U;
    task = rv_spawn(ctx, 0U, deadline, rv_cancel_entry, "rv-cancel");
    if (!rv_wait_hrtimer_armed(task, RV_WAIT_TICKS))
        panic("review-timebase: cancel worker never armed its hrtimer");
    kt_task_unblock(task);

    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[0].rq_lock);
    if (task->timing.hrtimer_deadline_ns != 0U)
        panic("review-timebase: early wake left a hrtimer deadline");
    kt_spin_unlock(&kt_cpus[0].rq_lock);
    arch_irq_restore(flags);

    rv_join(task, "cancel");
    if (kt_atomic_load_acquire_u32(&ctx->cancel_early_ok) != 1U)
        panic("review-timebase: external wake was not early");
    if (kt_atomic_load_acquire_u32(&ctx->cancel_second_ok) != 1U ||
        kt_atomic_load_acquire_u32(&ctx->cancel_done) != 1U)
        panic("review-timebase: re-sleep after cancellation failed");
    if (!rv_hrtimer_empty())
        panic("review-timebase: hrtimer queue not empty after cancel");
    console_write("TEST PASS: review-hrtimer-cancel-wake\n");
    console_write("TEST PASS: review-hrtimer-resleep\n");
}

static void rv_check_immediate(struct rv_ctx *ctx)
{
    uint64_t now = kt_time_now_ns();

    kt_task_sleep_ticks(0U);
    kt_task_sleep_until_ns(now);
    if (kt_atomic_load_acquire_u32(&ctx->cancel_done) != 1U)
        panic("review-timebase: immediate sleep lost previous state");
    if (!rv_hrtimer_empty())
        panic("review-timebase: immediate sleep armed the hrtimer");
    console_write("TEST PASS: review-sleep-immediate\n");
}

static void rv_controller_entry(void *arg)
{
    struct rv_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("review-timebase: controller ran on cpu %u",
              this_cpu()->cpu_index);
    if (kt_sched_current() != ctx->controller)
        panic("review-timebase: controller pointer mismatch");

    rv_check_time_conversions(ctx);
    rv_check_monotonic(ctx);
    rv_check_order_group(ctx);
    rv_check_same_deadline_group(ctx);
    rv_check_cancel_group(ctx);
    rv_check_immediate(ctx);
    console_write("TEST PASS: review-timebase\n");

    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_review_timebase(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("review-timebase selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("review-timebase selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("review-timebase: timer/IF setup is wrong");
    if (!kt_time_highres_available() || !kt_hrtimer_available() ||
        !kt_timer_oneshot_enabled())
        panic("review-timebase selftest requires the TSC-deadline timer");

    controller = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, KT_SCHED_RT_PRIO_MAX,
                                   rv_controller_entry, &rv,
                                   "rv-controller");
    if (controller == NULL)
        panic("review-timebase: task pool exhausted");
    rv.controller = controller;
    kt_sched_enqueue(controller);

    kt_sched_schedule();
    cpu_idle_loop();
}
