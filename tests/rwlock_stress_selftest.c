#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "kt/list.h"
#include "panic.h"
#include "platform.h"
#include "kt/rwlock.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

/*
 * rwlock 多 reader / 多 writer 并发压力测试。
 *
 * 4 个 reader 和 2 个 writer 都以 unpinned fair 任务运行，在 hold 期间执行
 * yield 以放大交错。每个 reader 核实读锁持有期间 writer_active 为 0；每个
 * writer 核实写锁持有期间不存在 active reader 或其他 writer。测试结束再检查
 * rwlock 回到空闲状态。
 */
#define RW_STRESS_READERS 4U
#define RW_STRESS_WRITERS 2U
#define RW_STRESS_TASKS (RW_STRESS_READERS + RW_STRESS_WRITERS)
#define RW_STRESS_READ_ITERS 200U
#define RW_STRESS_WRITE_ITERS 50U
#define RW_STRESS_TIMEOUT 5000U

struct rw_stress_ctx;

struct rw_stress_arg {
    struct rw_stress_ctx *ctx;
    uint32_t index;
    bool writer;
};

struct rw_stress_ctx {
    kt_rwlock_t lock;
    kt_wait_queue_t ready_wq;
    kt_wait_queue_t done_wq;
    kt_wait_queue_t park_wq;

    volatile uint32_t ready;
    volatile uint32_t done;

    uint32_t active_readers;
    uint32_t writer_active;
    uint32_t violation;

    struct kt_task *controller;
    struct kt_task *workers[RW_STRESS_TASKS];
    struct rw_stress_arg args[RW_STRESS_TASKS];
};

static struct rw_stress_ctx rw_stress_ctx;

static bool ready_ready(void *arg)
{
    struct rw_stress_ctx *ctx = arg;

    return ctx->ready == RW_STRESS_TASKS;
}

static bool done_ready(void *arg)
{
    struct rw_stress_ctx *ctx = arg;

    return ctx->done == RW_STRESS_TASKS;
}

static void mark_ready(void *arg)
{
    struct rw_stress_ctx *ctx = arg;

    ctx->ready++;
}

static void mark_done(void *arg)
{
    struct rw_stress_ctx *ctx = arg;

    ctx->done++;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void park_forever(struct rw_stress_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("rw-stress: park condition became true");
    panic("rw-stress: parked task returned");
}

static bool rwlock_is_clean(struct rw_stress_ctx *ctx)
{
    return ctx->lock.readers == 0U && ctx->lock.writer == NULL &&
           !ctx->lock.writer_handoff &&
           kt_list_is_empty(&ctx->lock.reader_waiters) &&
           kt_list_is_empty(&ctx->lock.writer_waiters) &&
           ctx->lock.lock.lock == 0U;
}

static void rw_stress_reader_entry(void *arg)
{
    struct rw_stress_arg *worker = arg;
    struct rw_stress_ctx *ctx = worker->ctx;

    kt_wait_queue_signal_all(&ctx->ready_wq, mark_ready, ctx);

    for (uint32_t i = 0U; i < RW_STRESS_READ_ITERS; i++) {
        kt_rwlock_read_lock(&ctx->lock);
        kt_atomic_fetch_add_u32(&ctx->active_readers, 1U);
        if (kt_atomic_load_acquire_u32(&ctx->writer_active) != 0U)
            kt_atomic_store_release_u32(&ctx->violation, 1U);
        kt_sched_yield();
        kt_atomic_fetch_add_u32(&ctx->active_readers, 0xFFFFFFFFU);
        kt_rwlock_read_unlock(&ctx->lock);
    }

    kt_wait_queue_signal_all(&ctx->done_wq, mark_done, ctx);
    park_forever(ctx);
}

static void rw_stress_writer_entry(void *arg)
{
    struct rw_stress_arg *worker = arg;
    struct rw_stress_ctx *ctx = worker->ctx;

    kt_wait_queue_signal_all(&ctx->ready_wq, mark_ready, ctx);

    for (uint32_t i = 0U; i < RW_STRESS_WRITE_ITERS; i++) {
        kt_rwlock_write_lock(&ctx->lock);
        if (kt_atomic_load_acquire_u32(&ctx->active_readers) != 0U ||
            kt_atomic_load_acquire_u32(&ctx->writer_active) != 0U)
            kt_atomic_store_release_u32(&ctx->violation, 1U);
        kt_atomic_store_release_u32(&ctx->writer_active, 1U);
        kt_sched_yield();
        kt_atomic_store_release_u32(&ctx->writer_active, 0U);
        kt_rwlock_write_unlock(&ctx->lock);
    }

    kt_wait_queue_signal_all(&ctx->done_wq, mark_done, ctx);
    park_forever(ctx);
}

static void rw_stress_controller_entry(void *arg)
{
    struct rw_stress_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("rw-stress: controller is not on cpu 0");
    if (!kt_wait_queue_wait(&ctx->ready_wq, ready_ready, ctx, 0U))
        panic("rw-stress: ready wait timed out");
    if (!kt_wait_queue_wait(&ctx->done_wq, done_ready, ctx, RW_STRESS_TIMEOUT))
        panic("rw-stress: done wait timed out");

    if (kt_atomic_load_acquire_u32(&ctx->violation) != 0U)
        panic("rw-stress: mutual exclusion invariant violated");
    if (kt_atomic_load_acquire_u32(&ctx->active_readers) != 0U)
        panic("rw-stress: active readers remain");
    if (kt_atomic_load_acquire_u32(&ctx->writer_active) != 0U)
        panic("rw-stress: active writer remains");
    if (!rwlock_is_clean(ctx))
        panic("rw-stress: rwlock left inconsistent");

    for (uint32_t i = 0U; i < RW_STRESS_TASKS; i++) {
        if (!kt_task_check_canary(ctx->workers[i]))
            panic("rw-stress: worker %u canary corrupted", i);
    }
    if (!kt_task_check_canary(ctx->controller))
        panic("rw-stress: controller canary corrupted");
    console_write("TEST PASS: rwlock-stress-readers\n");
    console_write("TEST PASS: rwlock-stress-writers\n");
    console_write("TEST PASS: rwlock-stress\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_rwlock_stress(void)
{
    if (KT_CONFIG_SMP_CPUS < 4U)
        panic("rwlock-stress selftest requires SMP>=4");
    if (arch_irq_enabled())
        panic("rwlock-stress selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_cpus[i].online || kt_cpus[i].idle_task == NULL)
            panic("rw-stress: cpu %u scheduler is not ready", i);
    }

    kt_wait_queue_init(&rw_stress_ctx.ready_wq);
    kt_wait_queue_init(&rw_stress_ctx.done_wq);
    kt_wait_queue_init(&rw_stress_ctx.park_wq);
    kt_rwlock_init(&rw_stress_ctx.lock);
    rw_stress_ctx.ready = 0U;
    rw_stress_ctx.done = 0U;
    rw_stress_ctx.active_readers = 0U;
    rw_stress_ctx.writer_active = 0U;
    rw_stress_ctx.violation = 0U;

    rw_stress_ctx.controller = kt_task_create_on(
        0U, rw_stress_controller_entry, &rw_stress_ctx, "stress-main");
    if (rw_stress_ctx.controller == NULL)
        panic("rw-stress: controller task creation failed");

    for (uint32_t i = 0U; i < RW_STRESS_TASKS; i++) {
        struct rw_stress_arg *worker = &rw_stress_ctx.args[i];

        worker->ctx = &rw_stress_ctx;
        worker->index = i;
        worker->writer = i >= RW_STRESS_READERS;
        rw_stress_ctx.workers[i] = kt_task_create_unpinned(
            worker->writer ? rw_stress_writer_entry
                           : rw_stress_reader_entry,
            worker,
            worker->writer ? "stress-writer" : "stress-reader");
        if (rw_stress_ctx.workers[i] == NULL)
            panic("rw-stress: worker %u task creation failed", i);
    }

    kt_sched_enqueue(rw_stress_ctx.controller);
    for (uint32_t i = 0U; i < RW_STRESS_TASKS; i++)
        kt_sched_enqueue(rw_stress_ctx.workers[i]);

    kt_sched_schedule();
    cpu_idle_loop();
}
