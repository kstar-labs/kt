#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/sched_prio.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"
#include "kt/waitqueue.h"

/*
 * 针对两条调度器唤醒/放置路径的补充审查压力测试；这两条路径过去在
 * 亲和性并发变更时会静默丢失操作：
 *   - 对处于 READY 但尚未入队状态的任务调用 kt_sched_enqueue()，同时另一颗
 *     CPU 持续修改其亲和性/pin 策略；
 *   - kt_sched_unblock() 唤醒一个 BLOCKED 等待者，同时另一颗 CPU 正在迁移它。
 */
#define RZ_ENQ_TASKS 8U
#define RZ_ENQ_PEER_ITERS 50000U
#define RZ_WAKE_PEER_ITERS 50000U
#define RZ_WAIT_TICKS 500U
#define RZ_FINISH_TICKS 1000U

struct rz_ctx {
    struct kt_task *controller;

    struct kt_task *enq_tasks[RZ_ENQ_TASKS];
    struct kt_task *enq_peer;
    uint32_t enq_started;
    uint32_t enq_go;
    uint32_t enq_stop;

    kt_wait_queue_t waitq;
    uint32_t condition;
    struct kt_task *waiter;
    struct kt_task *wake_peer;
    uint32_t wake_started;
    uint32_t wake_go;
    uint32_t wake_stop;
    uint32_t waiter_done;
};

static struct rz_ctx rz;

static void rz_simple_exit(void *arg)
{
    (void)arg;
    kt_task_exit(0);
}

static bool rz_wait_flag_busy(uint32_t *flag, uint32_t timeout_ticks)
{
    uint32_t start = kt_timer_ticks_of(0);

    for (;;) {
        uint32_t now;

        if (kt_atomic_load_acquire_u32(flag) != 0U)
            return true;
        now = kt_timer_ticks_of(0);
        if (kt_timer_tick_reached(now, start + timeout_ticks))
            return false;
        arch_cpu_relax();
    }
}

static bool rz_wait_blocked_on_wq(struct kt_task *task, kt_wait_queue_t *wq)
{
    uint32_t start = kt_timer_ticks_of(0);

    for (;;) {
        uint64_t flags = arch_irq_save();
        bool blocked;
        uint32_t now;

        kt_spin_lock(&kt_cpus[0].rq_lock);
        blocked = task->state == KT_TASK_STATE_BLOCKED && !task->cpu.on_cpu &&
                  task->wait.queue == wq;
        kt_spin_unlock(&kt_cpus[0].rq_lock);
        arch_irq_restore(flags);

        if (blocked)
            return true;
        now = kt_timer_ticks_of(0);
        if (kt_timer_tick_reached(now, start + RZ_WAIT_TICKS))
            return false;
        kt_task_sleep_ticks(1U);
    }
}

static bool rz_wait_done(uint32_t *done)
{
    uint32_t start = kt_timer_ticks_of(0);

    for (;;) {
        uint32_t now;

        if (kt_atomic_load_acquire_u32(done) != 0U)
            return true;
        now = kt_timer_ticks_of(0);
        if (kt_timer_tick_reached(now, start + RZ_FINISH_TICKS))
            return false;
        kt_task_sleep_ticks(1U);
    }
}

static void rz_join_ok(struct kt_task *task, const char *what)
{
    int status = -1;

    if (!kt_task_join(task, &status) || status != 0)
        panic("review-races: %s join failed status=%d", what, status);
}

static void rz_enq_peer_entry(void *arg)
{
    struct rz_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 1U)
        panic("review-races: enqueue peer ran on cpu %u",
              this_cpu()->cpu_index);
    kt_atomic_store_release_u32(&ctx->enq_started, 1U);
    while (kt_atomic_load_acquire_u32(&ctx->enq_go) == 0U)
        arch_cpu_relax();

    for (uint32_t i = 0U;
         i < RZ_ENQ_PEER_ITERS &&
         kt_atomic_load_acquire_u32(&ctx->enq_stop) == 0U;
         i++) {
        struct kt_task *task = ctx->enq_tasks[i % RZ_ENQ_TASKS];
        uint32_t choice = i % 4U;
        uint32_t cpu;

        if (choice == 0U)
            cpu = 0U;
        else if (choice == 1U)
            cpu = 1U;
        else if (choice == 2U)
            cpu = 2U;
        else
            cpu = KT_CPU_AFFINITY_ANY;
        (void)kt_task_set_affinity(task, cpu);
    }
    kt_task_exit(0);
}

static bool rz_condition(void *arg)
{
    struct rz_ctx *ctx = arg;

    return kt_atomic_load_acquire_u32(&ctx->condition) != 0U;
}

static void rz_set_condition(void *arg)
{
    struct rz_ctx *ctx = arg;

    kt_atomic_store_release_u32(&ctx->condition, 1U);
}

static void rz_waiter_entry(void *arg)
{
    struct rz_ctx *ctx = arg;

    if (!kt_wait_queue_wait(&ctx->waitq, rz_condition, ctx, 0U))
        panic("review-races: waiter returned false");
    kt_atomic_store_release_u32(&ctx->waiter_done, 1U);
    kt_task_exit(0);
}

static void rz_wake_peer_entry(void *arg)
{
    struct rz_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 2U)
        panic("review-races: wake peer ran on cpu %u",
              this_cpu()->cpu_index);
    kt_atomic_store_release_u32(&ctx->wake_started, 1U);
    while (kt_atomic_load_acquire_u32(&ctx->wake_go) == 0U)
        arch_cpu_relax();

    for (uint32_t i = 0U;
         i < RZ_WAKE_PEER_ITERS &&
         kt_atomic_load_acquire_u32(&ctx->wake_stop) == 0U;
         i++) {
        uint32_t cpu = (i % 3U == 0U) ? 0U :
                       (i % 3U == 1U) ? 1U : KT_CPU_AFFINITY_ANY;
        (void)kt_task_set_affinity(ctx->waiter, cpu);
    }
    kt_task_exit(0);
}

static void rz_enqueue_group(struct rz_ctx *ctx)
{
    for (uint32_t i = 0U; i < RZ_ENQ_TASKS; i++) {
        ctx->enq_tasks[i] = kt_task_create_on(0U, rz_simple_exit, NULL,
                                            "rz-enq");
        if (ctx->enq_tasks[i] == NULL)
            panic("review-races: task pool exhausted (enqueue)");
    }
    ctx->enq_started = 0U;
    ctx->enq_go = 0U;
    ctx->enq_stop = 0U;
    ctx->enq_peer = kt_task_create_rt_on(1U, KT_TASK_SCHED_FIFO, 80U,
                                      rz_enq_peer_entry, ctx, "rz-enq-peer");
    if (ctx->enq_peer == NULL)
        panic("review-races: enqueue peer allocation failed");
    kt_sched_enqueue(ctx->enq_peer);
    if (!rz_wait_flag_busy(&ctx->enq_started, RZ_WAIT_TICKS))
        panic("review-races: enqueue peer did not start");
    kt_atomic_store_release_u32(&ctx->enq_go, 1U);
    kt_task_sleep_ticks(1U);

    for (uint32_t i = 0U; i < RZ_ENQ_TASKS; i++)
        kt_sched_enqueue(ctx->enq_tasks[i]);
    kt_atomic_store_release_u32(&ctx->enq_stop, 1U);
    rz_join_ok(ctx->enq_peer, "enqueue peer");
    ctx->enq_peer = NULL;

    for (uint32_t i = 0U; i < RZ_ENQ_TASKS; i++) {
        rz_join_ok(ctx->enq_tasks[i], "enqueue task");
        ctx->enq_tasks[i] = NULL;
    }
    console_write("TEST PASS: review-enqueue-affinity-race\n");
}

static void rz_wake_group(struct rz_ctx *ctx)
{
    kt_wait_queue_init(&ctx->waitq);
    ctx->condition = 0U;
    ctx->wake_started = 0U;
    ctx->wake_go = 0U;
    ctx->wake_stop = 0U;
    ctx->waiter_done = 0U;

    ctx->waiter = kt_task_create_on(1U, rz_waiter_entry, ctx, "rz-waiter");
    if (ctx->waiter == NULL)
        panic("review-races: waiter allocation failed");
    kt_sched_enqueue(ctx->waiter);
    if (!rz_wait_blocked_on_wq(ctx->waiter, &ctx->waitq))
        panic("review-races: waiter did not block on waitq");
    if (!kt_task_set_affinity(ctx->waiter, KT_CPU_AFFINITY_ANY) ||
        ctx->waiter->cpu.pinned || ctx->waiter->cpu.affinity != 1U)
        panic("review-races: waiter unpin failed");

    ctx->wake_peer = kt_task_create_rt_on(2U, KT_TASK_SCHED_FIFO, 80U,
                                       rz_wake_peer_entry, ctx,
                                       "rz-wake-peer");
    if (ctx->wake_peer == NULL)
        panic("review-races: wake peer allocation failed");
    kt_sched_enqueue(ctx->wake_peer);
    if (!rz_wait_flag_busy(&ctx->wake_started, RZ_WAIT_TICKS))
        panic("review-races: wake peer did not start");
    kt_atomic_store_release_u32(&ctx->wake_go, 1U);
    kt_task_sleep_ticks(1U);

    kt_wait_queue_signal_one(&ctx->waitq, rz_set_condition, ctx);
    kt_atomic_store_release_u32(&ctx->wake_stop, 1U);
    rz_join_ok(ctx->wake_peer, "wake peer");
    ctx->wake_peer = NULL;

    if (!rz_wait_done(&ctx->waiter_done))
        panic("review-races: wake was lost after concurrent migration");
    rz_join_ok(ctx->waiter, "waiter");
    ctx->waiter = NULL;
    console_write("TEST PASS: review-wake-affinity-race\n");
}

static void rz_controller_entry(void *arg)
{
    struct rz_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("review-races: controller ran on cpu %u",
              this_cpu()->cpu_index);
    if (kt_sched_current() != ctx->controller)
        panic("review-races: controller pointer mismatch");

    rz_enqueue_group(ctx);
    rz_wake_group(ctx);
    console_write("TEST PASS: review-races\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_review_races(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS < 4U)
        panic("review-races selftest requires SMP>=4");
    if (arch_irq_enabled())
        panic("review-races selftest requires a quiescent setup");
    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_atomic_load_acquire_u32(&kt_cpus[i].online))
            panic("review-races: cpu %u is not online", i);
        if (i != 0U && kt_cpus[i].idle_task == NULL)
            panic("review-races: cpu %u scheduler is not ready", i);
    }

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("review-races: timer/IF setup is wrong");

    controller = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, KT_SCHED_RT_PRIO_MAX,
                                   rz_controller_entry, &rz,
                                   "rz-controller");
    if (controller == NULL)
        panic("review-races: task pool exhausted");
    rz.controller = controller;
    kt_sched_enqueue(controller);

    kt_sched_schedule();
    cpu_idle_loop();
}
