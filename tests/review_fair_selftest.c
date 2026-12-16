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
#include "types.h"

/*
 * 补充审查覆盖：现有自测未涉及的 fair 调度行为：
 *   - 两个 hog 都存活时修改某个可运行任务的权重，会改变后续的 CPU 份额；
 *   - 新入队任务的 vruntime 会被钳制到该 CPU 可运行 fair 任务的 vruntime
 *     下限，而不是沿用旧的较低值。
 */
#define RF_WINDOW_TICKS 120U
#define RF_WARMUP_TICKS 20U
#define RF_WEIGHT_DEFAULT 1024U
#define RF_WEIGHT_HEAVY 2048U
#define RF_YIELD_B_VRUNTIME 10000U

struct rf_ctx;

struct rf_arg {
    struct rf_ctx *ctx;
    uint32_t index;
};

struct rf_ctx {
    struct task *controller;
    struct rf_arg args[2];
    uint32_t stop[2];
};

static struct rf_ctx rf;

struct rf_yield_ctx {
    uint32_t a_first;
    uint32_t a_after_yield;
    uint32_t b_before_a_resume;
    struct task *a;
    struct task *b;
};

static struct rf_yield_ctx rf_yield;

static void rf_yield_a_entry(void *arg)
{
    struct rf_yield_ctx *ctx = arg;
    uint64_t flags = arch_irq_save();
    struct task *cur = sched_current();

    atomic_store_release_u32(&ctx->a_first, 1U);
    cur->preempt_count = 0U;
    sched_yield();
    atomic_store_release_u32(&ctx->a_after_yield, 1U);
    arch_irq_restore(flags);
    task_exit(0);
}

static void rf_yield_b_entry(void *arg)
{
    struct rf_yield_ctx *ctx = arg;
    struct task *cur = sched_current();

    if (atomic_load_acquire_u32(&ctx->a_first) != 0U &&
        atomic_load_acquire_u32(&ctx->a_after_yield) == 0U)
        atomic_store_release_u32(&ctx->b_before_a_resume, 1U);
    cur->preempt_count = 0U;
    task_exit(0);
}

static void rf_hog_entry(void *arg)
{
    struct rf_arg *wa = arg;
    struct rf_ctx *ctx = wa->ctx;

    if (this_cpu()->cpu_index != 0U)
        panic("review-fair: hog ran on cpu %u", this_cpu()->cpu_index);
    while (atomic_load_acquire_u32(&ctx->stop[wa->index]) == 0U)
        arch_cpu_relax();
    task_exit(0);
}

static void rf_quick_exit_entry(void *arg)
{
    (void)arg;
    if (this_cpu()->cpu_index != 0U)
        panic("review-fair: quick task ran on cpu %u",
              this_cpu()->cpu_index);
    task_exit(0);
}

static struct task *rf_spawn(struct rf_ctx *ctx, uint32_t index,
                             void (*entry)(void *), const char *name)
{
    struct task *task;

    if (index >= 2U)
        panic("review-fair: invalid worker index %u", index);
    ctx->args[index].ctx = ctx;
    ctx->args[index].index = index;
    task = task_create_on(0U, entry, &ctx->args[index], name);
    if (task == NULL)
        panic("review-fair: task pool exhausted");
    sched_enqueue(task);
    return task;
}

static void rf_read_runtime(struct task *a, struct task *b,
                            uint64_t *av, uint64_t *bv)
{
    uint64_t flags = arch_irq_save();

    spin_lock(&cpus[0].rq_lock);
    *av = a->sched.runtime_ticks;
    *bv = b->sched.runtime_ticks;
    spin_unlock(&cpus[0].rq_lock);
    arch_irq_restore(flags);
}

static void rf_join_ok(struct task *task, const char *what)
{
    int status = -1;

    if (!task_join(task, &status) || status != 0)
        panic("review-fair: %s join failed status=%d", what, status);
}

static void rf_stop_hogs(struct rf_ctx *ctx, struct task *a, struct task *b)
{
    atomic_store_release_u32(&ctx->stop[0], 1U);
    atomic_store_release_u32(&ctx->stop[1], 1U);
    rf_join_ok(a, "hog0");
    rf_join_ok(b, "hog1");
}

static void rf_check_yield_tail(void)
{
    struct rf_yield_ctx *ctx = &rf_yield;
    uint64_t flags;
    int status = -1;

    ctx->a_first = 0U;
    ctx->a_after_yield = 0U;
    ctx->b_before_a_resume = 0U;
    ctx->a = task_create_on(0U, rf_yield_a_entry, ctx, "rf-yield-a");
    if (ctx->a == NULL)
        panic("review-fair: yield A allocation failed");
    ctx->b = task_create_on(0U, rf_yield_b_entry, ctx, "rf-yield-b");
    if (ctx->b == NULL)
        panic("review-fair: yield B allocation failed");

    /*
     * 让 A 先运行，并给 A/B 预置 preempt_count 防止 timer 在入口标志
     * 建立前穿插。A 以关中断的 sched_yield() 让出：修复后应把 A 排到
     * runq 尾部，B 先运行；旧实现会因 A 的 vruntime 更低而立刻选回 A。
     */
    flags = arch_irq_save();
    ctx->a->sched.vruntime = 1U;
    ctx->b->sched.vruntime = RF_YIELD_B_VRUNTIME;
    ctx->a->preempt_count = 1U;
    ctx->b->preempt_count = 1U;
    sched_enqueue(ctx->a);
    sched_enqueue(ctx->b);
    arch_irq_restore(flags);

    if (!task_join(ctx->a, &status) || status != 0)
        panic("review-fair: yield A join failed status=%d", status);
    status = -1;
    if (!task_join(ctx->b, &status) || status != 0)
        panic("review-fair: yield B join failed status=%d", status);
    ctx->a = NULL;
    ctx->b = NULL;
    if (ctx->a_first != 1U || ctx->a_after_yield != 1U ||
        ctx->b_before_a_resume != 1U)
        panic("review-fair: yield order first=%u after=%u b_before=%u",
              ctx->a_first, ctx->a_after_yield, ctx->b_before_a_resume);
    console_write("TEST PASS: review-fair-yield\n");
}

static void rf_check_dynamic_weight(struct rf_ctx *ctx)
{
    struct task *worker0;
    struct task *worker1;
    uint64_t a0;
    uint64_t b0;
    uint64_t a1;
    uint64_t b1;
    uint64_t da;
    uint64_t db;

    ctx->stop[0] = 0U;
    ctx->stop[1] = 0U;
    worker0 = rf_spawn(ctx, 0U, rf_hog_entry, "rf-hog0");
    worker1 = rf_spawn(ctx, 1U, rf_hog_entry, "rf-hog1");

    if (!task_set_weight(worker0, RF_WEIGHT_DEFAULT) ||
        !task_set_weight(worker1, RF_WEIGHT_DEFAULT))
        panic("review-fair: initial weight setup failed");

    task_sleep_ticks(RF_WINDOW_TICKS);
    rf_read_runtime(worker0, worker1, &a0, &b0);
    if (a0 == 0U || b0 == 0U)
        panic("review-fair: equal-weight hogs did not run a=%llu b=%llu",
              (unsigned long long)a0, (unsigned long long)b0);
    if (b0 * 100U < a0 * 70U || b0 * 100U > a0 * 130U)
        panic("review-fair: equal-weight window skewed a=%llu b=%llu",
              (unsigned long long)a0, (unsigned long long)b0);

    if (!task_set_weight(worker1, RF_WEIGHT_HEAVY))
        panic("review-fair: dynamic weight update failed");
    task_sleep_ticks(RF_WINDOW_TICKS);
    rf_read_runtime(worker0, worker1, &a1, &b1);
    if (a1 <= a0 || b1 <= b0)
        panic("review-fair: no runtime accumulated in second window");
    da = a1 - a0;
    db = b1 - b0;
    if (db * 100U < da * 170U || db * 100U > da * 230U)
        panic("review-fair: dynamic weight ratio wrong da=%llu db=%llu",
              (unsigned long long)da, (unsigned long long)db);

    rf_stop_hogs(ctx, worker0, worker1);
    console_printf("review-fair: equal=%llu/%llu weighted=%llu/%llu\n",
                   (unsigned long long)a0, (unsigned long long)b0,
                   (unsigned long long)da, (unsigned long long)db);
    console_write("TEST PASS: review-weight-dynamic\n");
}

static void rf_check_vruntime_floor(struct rf_ctx *ctx)
{
    struct task *hog;
    struct task *quick;
    uint64_t hog_vruntime;
    uint64_t quick_vruntime;
    uint64_t flags;

    ctx->stop[0] = 0U;
    hog = rf_spawn(ctx, 0U, rf_hog_entry, "rf-floor-hog");
    task_sleep_ticks(RF_WARMUP_TICKS);

    flags = arch_irq_save();
    spin_lock(&cpus[0].rq_lock);
    hog_vruntime = hog->sched.vruntime;
    spin_unlock(&cpus[0].rq_lock);
    arch_irq_restore(flags);
    if (hog_vruntime == 0U)
        panic("review-fair: floor hog did not accumulate vruntime");

    quick = task_create_on(0U, rf_quick_exit_entry, NULL, "rf-floor-quick");
    if (quick == NULL)
        panic("review-fair: task pool exhausted");
    quick->sched.vruntime = 0U;
    sched_enqueue(quick);

    flags = arch_irq_save();
    spin_lock(&cpus[0].rq_lock);
    hog_vruntime = hog->sched.vruntime;
    quick_vruntime = quick->sched.vruntime;
    spin_unlock(&cpus[0].rq_lock);
    arch_irq_restore(flags);
    if (quick_vruntime < hog_vruntime || quick_vruntime != hog_vruntime)
        panic("review-fair: floor clamp failed hog=%llu quick=%llu",
              (unsigned long long)hog_vruntime,
              (unsigned long long)quick_vruntime);

    rf_join_ok(quick, "floor quick");
    atomic_store_release_u32(&ctx->stop[0], 1U);
    rf_join_ok(hog, "floor hog");
    console_write("TEST PASS: review-vruntime-floor\n");
}

static void rf_check_weight_bounds(void)
{
    struct task *task = task_create_on(0U, rf_quick_exit_entry, NULL,
                                       "rf-weight-bounds");

    if (task == NULL)
        panic("review-fair: weight bounds allocation failed");
    if (!task_set_weight(task, SCHED_WEIGHT_MIN) ||
        task->sched.weight != SCHED_WEIGHT_MIN)
        panic("review-fair: minimum weight rejected");
    if (!task_set_weight(task, SCHED_WEIGHT_MAX) ||
        task->sched.weight != SCHED_WEIGHT_MAX)
        panic("review-fair: maximum weight rejected");
    sched_enqueue(task);
    rf_join_ok(task, "weight bounds");
    console_write("TEST PASS: review-weight-bounds\n");
}

static void rf_controller_entry(void *arg)
{
    struct rf_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("review-fair: controller ran on cpu %u",
              this_cpu()->cpu_index);
    if (sched_current() != ctx->controller)
        panic("review-fair: controller pointer mismatch");

    rf_check_yield_tail();
    rf_check_dynamic_weight(ctx);
    rf_check_weight_bounds();
    rf_check_vruntime_floor(ctx);
    console_write("TEST PASS: review-fair\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_review_fair(void)
{
    struct task *controller;

    if (CONFIG_SMP_CPUS != 1U)
        panic("review-fair selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("review-fair selftest requires a quiescent setup");

    task_init_boot();
    sched_init(&task_boot);
    timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("review-fair: timer/IF setup is wrong");

    controller = task_create_rt_on(0U, TASK_SCHED_FIFO, SCHED_RT_PRIO_MAX,
                                   rf_controller_entry, &rf,
                                   "rf-controller");
    if (controller == NULL)
        panic("review-fair: task pool exhausted");
    rf.controller = controller;
    sched_enqueue(controller);

    sched_schedule();
    cpu_idle_loop();
}
