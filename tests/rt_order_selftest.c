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

#define RT_PRIO_HI         80U
#define RT_PRIO_LO         20U
#define RT_PRIO_FIFO       50U
#define RT_PRIO_RR         50U
#define RT_ORDER_WORK_TICKS 2U
#define RT_FIFO_WORK_TICKS  5U
#define RT_RR_MAX_TICKS     30U
#define RT_ORDER_TIMEOUT    200U

struct rt_order_ctx {
    kt_wait_queue_t park_wq;
    kt_wait_queue_t prio_wq;
    kt_wait_queue_t fifo_wq;
    kt_wait_queue_t rr_wq;

    volatile uint32_t prio_done_flag;
    volatile uint32_t fifo_done_flag;
    volatile uint32_t rr_done_flag;
    volatile uint32_t fair_loops;

    uint32_t prio_done;
    volatile uint32_t prio_order[2];
    volatile uint32_t prio_fair_changed;

    uint32_t fifo_done;
    volatile uint32_t fifo_order[2];
    volatile uint32_t fifo_b_ran;
    volatile uint32_t fifo_a_b_ran;
    volatile uint32_t fifo_a_trap_delta;
    volatile uint32_t fifo_a_fair_delta;
    volatile uint32_t fifo_b_fair_delta;

    volatile uint32_t rr_order[2];
    uint32_t rr_b_ran;
    volatile uint32_t rr_seen_b;
    volatile uint32_t rr_elapsed;
    volatile uint32_t rr_fair_delta;

    struct kt_task *controller;
    struct kt_task *fair_hog;
    struct kt_task *prio_hi;
    struct kt_task *prio_lo;
    struct kt_task *fifo_a;
    struct kt_task *fifo_b;
    struct kt_task *rr_a;
    struct kt_task *rr_b;
};

static struct rt_order_ctx rt_order_ctx;

static bool rt_flag_ready(void *arg)
{
    volatile uint32_t *flag = arg;

    return *flag != 0U;
}

static void rt_set_flag(void *arg)
{
    volatile uint32_t *flag = arg;

    *flag = 1U;
}

static bool rt_never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void rt_park(void)
{
    if (kt_wait_queue_wait(&rt_order_ctx.park_wq, rt_never_ready, NULL, 0U))
        panic("rt-order: parked task's condition became true");
    panic("rt-order: parked task returned");
}

static void rt_order_wait(kt_wait_queue_t *wq, volatile uint32_t *flag,
                          const char *what)
{
    if (!kt_wait_queue_wait(wq, rt_flag_ready, (void *)flag, RT_ORDER_TIMEOUT))
        panic("rt-order: timeout waiting for %s", what);
}

static void rt_fair_hog_entry(void *arg)
{
    (void)arg;
    for (;;)
        rt_order_ctx.fair_loops++;
}

static void rt_order_prio_worker(uint32_t id, uint32_t priority)
{
    struct kt_task *cur = kt_sched_current();
    struct kt_cpu *cpu = this_cpu();
    uint32_t before;
    uint32_t after;
    uint32_t start;
    uint32_t pos;

    if (cur == NULL || !kt_task_sched_is_rt(cur) ||
        cur->sched.policy != KT_TASK_SCHED_FIFO ||
        cur->sched.rt_priority != priority)
        panic("rt-order: priority worker class/policy wrong");

    before = rt_order_ctx.fair_loops;
    start = kt_timer_ticks_of(cpu->cpu_index);
    while (kt_timer_ticks_of(cpu->cpu_index) - start <
           RT_ORDER_WORK_TICKS)
        arch_cpu_relax();
    after = rt_order_ctx.fair_loops;
    if (before != after)
        rt_order_ctx.prio_fair_changed = 1U;

    pos = kt_atomic_fetch_add_u32(&rt_order_ctx.prio_done, 1U);
    if (pos >= 2U)
        panic("rt-order: priority done overflow");
    rt_order_ctx.prio_order[pos] = id;
    if (pos + 1U == 2U)
        kt_wait_queue_signal_one(&rt_order_ctx.prio_wq, rt_set_flag,
                              (void *)&rt_order_ctx.prio_done_flag);
    rt_park();
}

static void rt_prio_hi_entry(void *arg)
{
    (void)arg;
    rt_order_prio_worker(1U, RT_PRIO_HI);
}

static void rt_prio_lo_entry(void *arg)
{
    (void)arg;
    rt_order_prio_worker(2U, RT_PRIO_LO);
}

static void rt_fifo_a_entry(void *arg)
{
    struct kt_task *cur = kt_sched_current();
    struct kt_cpu *cpu = this_cpu();
    uint32_t fair_before;
    uint32_t trap_before;
    uint32_t start;
    uint32_t pos;

    (void)arg;
    if (cur == NULL || !kt_task_sched_is_rt(cur) ||
        cur->sched.policy != KT_TASK_SCHED_FIFO ||
        cur->sched.rt_priority != RT_PRIO_FIFO || cur->sched.rt_slice != 0U)
        panic("rt-order: FIFO A class/policy wrong");

    pos = kt_atomic_fetch_add_u32(&rt_order_ctx.fifo_done, 1U);
    if (pos >= 2U)
        panic("rt-order: FIFO done overflow");
    rt_order_ctx.fifo_order[pos] = 1U;

    fair_before = rt_order_ctx.fair_loops;
    trap_before = host_cpu_of(cpu)->trap_sched_count;
    start = kt_timer_ticks_of(cpu->cpu_index);
    while (kt_timer_ticks_of(cpu->cpu_index) - start <
           RT_FIFO_WORK_TICKS)
        arch_cpu_relax();

    rt_order_ctx.fifo_a_b_ran = rt_order_ctx.fifo_b_ran;
    rt_order_ctx.fifo_a_trap_delta = host_cpu_of(cpu)->trap_sched_count - trap_before;
    rt_order_ctx.fifo_a_fair_delta = rt_order_ctx.fair_loops - fair_before;
    rt_park();
}

static void rt_fifo_b_entry(void *arg)
{
    struct kt_task *cur = kt_sched_current();
    uint32_t fair_before;
    uint32_t pos;

    (void)arg;
    if (cur == NULL || !kt_task_sched_is_rt(cur) ||
        cur->sched.policy != KT_TASK_SCHED_FIFO ||
        cur->sched.rt_priority != RT_PRIO_FIFO || cur->sched.rt_slice != 0U)
        panic("rt-order: FIFO B class/policy wrong");

    fair_before = rt_order_ctx.fair_loops;
    pos = kt_atomic_fetch_add_u32(&rt_order_ctx.fifo_done, 1U);
    if (pos >= 2U)
        panic("rt-order: FIFO done overflow");
    rt_order_ctx.fifo_order[pos] = 2U;

    rt_order_ctx.fifo_b_ran = 1U;
    rt_order_ctx.fifo_b_fair_delta =
        rt_order_ctx.fair_loops - fair_before;
    kt_wait_queue_signal_one(&rt_order_ctx.fifo_wq, rt_set_flag,
                          (void *)&rt_order_ctx.fifo_done_flag);
    rt_park();
}

static void rt_rr_a_entry(void *arg)
{
    struct kt_task *cur = kt_sched_current();
    struct kt_cpu *cpu = this_cpu();
    uint32_t fair_before;
    uint32_t start;
    uint32_t now;

    (void)arg;
    if (cur == NULL || !kt_task_sched_is_rt(cur) ||
        cur->sched.policy != KT_TASK_SCHED_RR ||
        cur->sched.rt_priority != RT_PRIO_RR)
        panic("rt-order: RR A class/policy wrong");

    /* RR 用 rr_order[0] 记录 A，用 rr_order[1] 记录 B。 */
    rt_order_ctx.rr_order[0] = 1U;

    fair_before = rt_order_ctx.fair_loops;
    start = kt_timer_ticks_of(cpu->cpu_index);
    for (;;) {
        now = kt_timer_ticks_of(cpu->cpu_index);
        if (kt_atomic_load_acquire_u32(&rt_order_ctx.rr_b_ran) != 0U ||
            now - start >= RT_RR_MAX_TICKS)
            break;
        arch_cpu_relax();
    }
    rt_order_ctx.rr_elapsed = kt_timer_ticks_of(cpu->cpu_index) -
                              start;
    rt_order_ctx.rr_seen_b = rt_order_ctx.rr_b_ran;
    rt_order_ctx.rr_fair_delta = rt_order_ctx.fair_loops - fair_before;

    kt_wait_queue_signal_one(&rt_order_ctx.rr_wq, rt_set_flag,
                          (void *)&rt_order_ctx.rr_done_flag);
    rt_park();
}

static void rt_rr_b_entry(void *arg)
{
    struct kt_task *cur = kt_sched_current();

    (void)arg;
    if (cur == NULL || !kt_task_sched_is_rt(cur) ||
        cur->sched.policy != KT_TASK_SCHED_RR ||
        cur->sched.rt_priority != RT_PRIO_RR)
        panic("rt-order: RR B class/policy wrong");

    rt_order_ctx.rr_order[1] = 2U;
    rt_order_ctx.rr_b_ran = 1U;
    rt_park();
}

static void rt_order_cleanup(void)
{
    kt_task_sleep_ticks(2U);
}

static void rt_order_controller_entry(void *arg)
{
    struct rt_order_ctx *ctx = &rt_order_ctx;
    struct kt_task *controller = kt_sched_current();
    uint64_t fair_start;

    (void)arg;
    if (this_cpu()->cpu_index != 0U || controller != ctx->controller)
        panic("rt-order: controller is on wrong cpu/task");
    if (controller->sched.policy != KT_TASK_SCHED_FIFO ||
        controller->sched.rt_priority != KT_SCHED_RT_PRIO_MAX)
        panic("rt-order: controller priority wrong");

    kt_wait_queue_init(&ctx->park_wq);
    kt_wait_queue_init(&ctx->prio_wq);
    kt_wait_queue_init(&ctx->fifo_wq);
    kt_wait_queue_init(&ctx->rr_wq);

    ctx->fair_hog = kt_task_create_on(0U, rt_fair_hog_entry, NULL, "rt-fair");
    if (ctx->fair_hog == NULL)
        panic("rt-order: task pool exhausted (fair)");
    ctx->prio_hi = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, RT_PRIO_HI,
                                     rt_prio_hi_entry, NULL, "rt-hi");
    ctx->prio_lo = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, RT_PRIO_LO,
                                     rt_prio_lo_entry, NULL, "rt-lo");
    ctx->fifo_a = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, RT_PRIO_FIFO,
                                    rt_fifo_a_entry, NULL, "rt-fifo-a");
    ctx->fifo_b = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, RT_PRIO_FIFO,
                                    rt_fifo_b_entry, NULL, "rt-fifo-b");
    ctx->rr_a = kt_task_create_rt_on(0U, KT_TASK_SCHED_RR, RT_PRIO_RR,
                                  rt_rr_a_entry, NULL, "rt-rr-a");
    ctx->rr_b = kt_task_create_rt_on(0U, KT_TASK_SCHED_RR, RT_PRIO_RR,
                                  rt_rr_b_entry, NULL, "rt-rr-b");
    if (ctx->prio_hi == NULL || ctx->prio_lo == NULL ||
        ctx->fifo_a == NULL || ctx->fifo_b == NULL ||
        ctx->rr_a == NULL || ctx->rr_b == NULL)
        panic("rt-order: task pool exhausted (rt)");
    if (ctx->prio_hi->sched.class != &kt_sched_class_rt ||
        ctx->rr_a->sched.policy != KT_TASK_SCHED_RR)
        panic("rt-order: created task class/policy wrong");

    kt_sched_enqueue(ctx->fair_hog);
    kt_task_sleep_ticks(2U);
    fair_start = ctx->fair_loops;
    if (fair_start == 0U)
        panic("rt-order: fair hog never ran");

    /* 1. 更高的 RT 优先级先运行，且 RC 任务观察不到 fair 任务的进展。 */
    kt_sched_enqueue(ctx->prio_lo);
    kt_sched_enqueue(ctx->prio_hi);
    rt_order_wait(&ctx->prio_wq, &ctx->prio_done_flag, "priority");
    if (ctx->prio_order[0] != 1U || ctx->prio_order[1] != 2U)
        panic("rt-order: priority order wrong %u,%u",
              ctx->prio_order[0], ctx->prio_order[1]);
    if (ctx->prio_fair_changed != 0U)
        panic("rt-order: fair task ran while RT tasks were ready");
    console_write("TEST PASS: rt-priority\n");
    rt_order_cleanup();

    /* 2. 当同优先级的对等任务在等待时，FIFO 任务不会因 tick 被轮转。 */
    kt_sched_enqueue(ctx->fifo_a);
    kt_sched_enqueue(ctx->fifo_b);
    rt_order_wait(&ctx->fifo_wq, &ctx->fifo_done_flag, "fifo");
    if (ctx->fifo_order[0] != 1U || ctx->fifo_order[1] != 2U)
        panic("rt-order: FIFO order wrong %u,%u",
              ctx->fifo_order[0], ctx->fifo_order[1]);
    if (ctx->fifo_a_b_ran != 0U)
        panic("rt-order: FIFO B ran before A blocked");
    if (ctx->fifo_a_trap_delta != 0U)
        panic("rt-order: FIFO A was scheduled from a trap (%u)",
              ctx->fifo_a_trap_delta);
    if (ctx->fifo_a_fair_delta != 0U || ctx->fifo_b_fair_delta != 0U)
        panic("rt-order: fair ran during FIFO test (%u/%u)",
              ctx->fifo_a_fair_delta, ctx->fifo_b_fair_delta);
    console_printf("rt-order: fifo_a_ticks=%u trap_sched_delta=0\n",
                   (unsigned int)RT_FIFO_WORK_TICKS);
    console_write("TEST PASS: rt-fifo\n");
    rt_order_cleanup();

    /* 3. 两个同优先级的 RR 任务按时间片共享 CPU。 */
    kt_sched_enqueue(ctx->rr_a);
    kt_sched_enqueue(ctx->rr_b);
    rt_order_wait(&ctx->rr_wq, &ctx->rr_done_flag, "rr");
    if (ctx->rr_order[0] != 1U || ctx->rr_order[1] != 2U)
        panic("rt-order: RR order wrong %u,%u",
              ctx->rr_order[0], ctx->rr_order[1]);
    if (ctx->rr_seen_b == 0U)
        panic("rt-order: RR peer never ran within %u ticks",
              RT_RR_MAX_TICKS);
    if (ctx->rr_elapsed < 5U || ctx->rr_elapsed > RT_RR_MAX_TICKS)
        panic("rt-order: RR switch at wrong tick %u", ctx->rr_elapsed);
    if (ctx->rr_fair_delta != 0U)
        panic("rt-order: fair ran during RR test (%u)",
              ctx->rr_fair_delta);
    console_printf("rt-order: rr_elapsed_ticks=%u\n", ctx->rr_elapsed);
    console_write("TEST PASS: rt-rr\n");
    console_write("TEST PASS: rt-order\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_rt_order(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("rt-order selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("rt-order selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("rt-order selftest: timer/IF setup is wrong");

    controller = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, KT_SCHED_RT_PRIO_MAX,
                                   rt_order_controller_entry, NULL,
                                   "rt-order-main");
    if (controller == NULL)
        panic("rt-order selftest: task pool exhausted");
    rt_order_ctx.controller = controller;
    kt_sched_enqueue(controller);
    kt_sched_schedule();
    cpu_idle_loop();
}
