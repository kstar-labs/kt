#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "sched.h"
#include "sched_prio.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"
#include "types.h"
#include "waitqueue.h"

/*
 * Review stress for the two scheduler wake/placement paths that used to
 * silently lose an operation when affinity changed concurrently:
 *   - sched_enqueue() on a READY-not-queued task while another CPU keeps
 *     changing its affinity/pin policy;
 *   - sched_unblock() waking a BLOCKED waiter while another CPU migrates it.
 */
#define RZ_ENQ_TASKS 8U
#define RZ_ENQ_PEER_ITERS 50000U
#define RZ_WAKE_PEER_ITERS 50000U
#define RZ_WAIT_TICKS 500U
#define RZ_FINISH_TICKS 1000U

struct rz_ctx {
    struct task *controller;

    struct task *enq_tasks[RZ_ENQ_TASKS];
    struct task *enq_peer;
    uint32_t enq_started;
    uint32_t enq_go;
    uint32_t enq_stop;

    wait_queue_t waitq;
    uint32_t condition;
    struct task *waiter;
    struct task *wake_peer;
    uint32_t wake_started;
    uint32_t wake_go;
    uint32_t wake_stop;
    uint32_t waiter_done;
};

static struct rz_ctx rz;

static void rz_simple_exit(void *arg)
{
    (void)arg;
    task_exit(0);
}

static bool rz_wait_flag_busy(uint32_t *flag, uint32_t timeout_ticks)
{
    uint32_t start = atomic_load_acquire_u32(&cpus[0].timer_ticks);

    for (;;) {
        uint32_t now;

        if (atomic_load_acquire_u32(flag) != 0U)
            return true;
        now = atomic_load_acquire_u32(&cpus[0].timer_ticks);
        if (timer_tick_reached(now, start + timeout_ticks))
            return false;
        arch_cpu_relax();
    }
}

static bool rz_wait_blocked_on_wq(struct task *task, wait_queue_t *wq)
{
    uint32_t start = atomic_load_acquire_u32(&cpus[0].timer_ticks);

    for (;;) {
        uint64_t flags = arch_irq_save();
        bool blocked;
        uint32_t now;

        spin_lock(&cpus[0].rq_lock);
        blocked = task->state == TASK_STATE_BLOCKED && !task->cpu.on_cpu &&
                  task->wait.queue == wq;
        spin_unlock(&cpus[0].rq_lock);
        arch_irq_restore(flags);

        if (blocked)
            return true;
        now = atomic_load_acquire_u32(&cpus[0].timer_ticks);
        if (timer_tick_reached(now, start + RZ_WAIT_TICKS))
            return false;
        task_sleep_ticks(1U);
    }
}

static bool rz_wait_done(uint32_t *done)
{
    uint32_t start = atomic_load_acquire_u32(&cpus[0].timer_ticks);

    for (;;) {
        uint32_t now;

        if (atomic_load_acquire_u32(done) != 0U)
            return true;
        now = atomic_load_acquire_u32(&cpus[0].timer_ticks);
        if (timer_tick_reached(now, start + RZ_FINISH_TICKS))
            return false;
        task_sleep_ticks(1U);
    }
}

static void rz_join_ok(struct task *task, const char *what)
{
    int status = -1;

    if (!task_join(task, &status) || status != 0)
        panic("review-races: %s join failed status=%d", what, status);
}

static void rz_enq_peer_entry(void *arg)
{
    struct rz_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 1U)
        panic("review-races: enqueue peer ran on cpu %u",
              this_cpu()->cpu_index);
    atomic_store_release_u32(&ctx->enq_started, 1U);
    while (atomic_load_acquire_u32(&ctx->enq_go) == 0U)
        arch_cpu_relax();

    for (uint32_t i = 0U;
         i < RZ_ENQ_PEER_ITERS &&
         atomic_load_acquire_u32(&ctx->enq_stop) == 0U;
         i++) {
        struct task *task = ctx->enq_tasks[i % RZ_ENQ_TASKS];
        uint32_t choice = i % 4U;
        uint32_t cpu;

        if (choice == 0U)
            cpu = 0U;
        else if (choice == 1U)
            cpu = 1U;
        else if (choice == 2U)
            cpu = 2U;
        else
            cpu = CPU_AFFINITY_ANY;
        (void)task_set_affinity(task, cpu);
    }
    task_exit(0);
}

static bool rz_condition(void *arg)
{
    struct rz_ctx *ctx = arg;

    return atomic_load_acquire_u32(&ctx->condition) != 0U;
}

static void rz_set_condition(void *arg)
{
    struct rz_ctx *ctx = arg;

    atomic_store_release_u32(&ctx->condition, 1U);
}

static void rz_waiter_entry(void *arg)
{
    struct rz_ctx *ctx = arg;

    if (!wait_queue_wait(&ctx->waitq, rz_condition, ctx, 0U))
        panic("review-races: waiter returned false");
    atomic_store_release_u32(&ctx->waiter_done, 1U);
    task_exit(0);
}

static void rz_wake_peer_entry(void *arg)
{
    struct rz_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 2U)
        panic("review-races: wake peer ran on cpu %u",
              this_cpu()->cpu_index);
    atomic_store_release_u32(&ctx->wake_started, 1U);
    while (atomic_load_acquire_u32(&ctx->wake_go) == 0U)
        arch_cpu_relax();

    for (uint32_t i = 0U;
         i < RZ_WAKE_PEER_ITERS &&
         atomic_load_acquire_u32(&ctx->wake_stop) == 0U;
         i++) {
        uint32_t cpu = (i % 3U == 0U) ? 0U :
                       (i % 3U == 1U) ? 1U : CPU_AFFINITY_ANY;
        (void)task_set_affinity(ctx->waiter, cpu);
    }
    task_exit(0);
}

static void rz_enqueue_group(struct rz_ctx *ctx)
{
    for (uint32_t i = 0U; i < RZ_ENQ_TASKS; i++) {
        ctx->enq_tasks[i] = task_create_on(0U, rz_simple_exit, NULL,
                                            "rz-enq");
        if (ctx->enq_tasks[i] == NULL)
            panic("review-races: task pool exhausted (enqueue)");
    }
    ctx->enq_started = 0U;
    ctx->enq_go = 0U;
    ctx->enq_stop = 0U;
    ctx->enq_peer = task_create_rt_on(1U, TASK_SCHED_FIFO, 80U,
                                      rz_enq_peer_entry, ctx, "rz-enq-peer");
    if (ctx->enq_peer == NULL)
        panic("review-races: enqueue peer allocation failed");
    sched_enqueue(ctx->enq_peer);
    if (!rz_wait_flag_busy(&ctx->enq_started, RZ_WAIT_TICKS))
        panic("review-races: enqueue peer did not start");
    atomic_store_release_u32(&ctx->enq_go, 1U);
    task_sleep_ticks(1U);

    for (uint32_t i = 0U; i < RZ_ENQ_TASKS; i++)
        sched_enqueue(ctx->enq_tasks[i]);
    atomic_store_release_u32(&ctx->enq_stop, 1U);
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
    wait_queue_init(&ctx->waitq);
    ctx->condition = 0U;
    ctx->wake_started = 0U;
    ctx->wake_go = 0U;
    ctx->wake_stop = 0U;
    ctx->waiter_done = 0U;

    ctx->waiter = task_create_on(1U, rz_waiter_entry, ctx, "rz-waiter");
    if (ctx->waiter == NULL)
        panic("review-races: waiter allocation failed");
    sched_enqueue(ctx->waiter);
    if (!rz_wait_blocked_on_wq(ctx->waiter, &ctx->waitq))
        panic("review-races: waiter did not block on waitq");
    if (!task_set_affinity(ctx->waiter, CPU_AFFINITY_ANY) ||
        ctx->waiter->cpu.pinned || ctx->waiter->cpu.affinity != 1U)
        panic("review-races: waiter unpin failed");

    ctx->wake_peer = task_create_rt_on(2U, TASK_SCHED_FIFO, 80U,
                                       rz_wake_peer_entry, ctx,
                                       "rz-wake-peer");
    if (ctx->wake_peer == NULL)
        panic("review-races: wake peer allocation failed");
    sched_enqueue(ctx->wake_peer);
    if (!rz_wait_flag_busy(&ctx->wake_started, RZ_WAIT_TICKS))
        panic("review-races: wake peer did not start");
    atomic_store_release_u32(&ctx->wake_go, 1U);
    task_sleep_ticks(1U);

    wait_queue_signal_one(&ctx->waitq, rz_set_condition, ctx);
    atomic_store_release_u32(&ctx->wake_stop, 1U);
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
    if (sched_current() != ctx->controller)
        panic("review-races: controller pointer mismatch");

    rz_enqueue_group(ctx);
    rz_wake_group(ctx);
    console_write("TEST PASS: review-races\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_review_races(void)
{
    struct task *controller;

    if (CONFIG_SMP_CPUS < 4U)
        panic("review-races selftest requires SMP>=4");
    if (arch_irq_enabled())
        panic("review-races selftest requires a quiescent setup");
    for (uint32_t i = 0U; i < CONFIG_SMP_CPUS; i++) {
        if (!atomic_load_acquire_u32(&cpus[i].online))
            panic("review-races: cpu %u is not online", i);
        if (i != 0U && cpus[i].idle_task == NULL)
            panic("review-races: cpu %u scheduler is not ready", i);
    }

    task_init_boot();
    sched_init(&task_boot);
    timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("review-races: timer/IF setup is wrong");

    controller = task_create_rt_on(0U, TASK_SCHED_FIFO, SCHED_RT_PRIO_MAX,
                                   rz_controller_entry, &rz,
                                   "rz-controller");
    if (controller == NULL)
        panic("review-races: task pool exhausted");
    rz.controller = controller;
    sched_enqueue(controller);

    sched_schedule();
    cpu_idle_loop();
}
