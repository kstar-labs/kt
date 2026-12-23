#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "kt/list.h"
#include "kt/mutex.h"
#include "panic.h"
#include "platform.h"
#include "kt/rwlock.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/time.h"
#include "kt/timer.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

/*
 * 混合读写性能对比：3 个 reader + 1 个 writer，分别用 mutex 和 kt_rwlock
 * 保护同一共享变量。reader 执行 read-only 临界区，writer 执行递增写临界区；
 * 每个 reader 5000 次，writer 1000 次，总和 16000 次操作。
 *
 * 该测试只记录性能观测值和共享变量最终值，不把速度比值作为通过/失败条件。
 */
#define MIXED_READERS 3U
#define MIXED_WRITERS 1U
#define MIXED_TASKS (MIXED_READERS + MIXED_WRITERS)
#define MIXED_READ_ITERS 5000U
#define MIXED_WRITE_ITERS 1000U
#define MIXED_TIMEOUT 3000U

enum mixed_kind {
    MIXED_MUTEX = 0,
    MIXED_RWLOCK = 1,
};

struct mixed_bench_ctx;

struct mixed_bench_arg {
    struct mixed_bench_ctx *ctx;
    enum mixed_kind kind;
    uint32_t cpu;
    uint32_t index;
    bool writer;
};

struct mixed_bench_ctx {
    kt_wait_queue_t ready_wq;
    kt_wait_queue_t go_wq;
    kt_wait_queue_t done_wq;
    kt_wait_queue_t park_wq;

    volatile uint32_t ready;
    volatile uint32_t go;
    volatile uint32_t done;
    volatile uint32_t shared;

    kt_mutex_t mutex;
    kt_rwlock_t rwlock;
    struct kt_task *workers[MIXED_TASKS];
};

static struct mixed_bench_ctx mixed_bench_ctx;
static struct mixed_bench_arg mixed_args[2][MIXED_TASKS];

static bool ready_ready(void *arg)
{
    struct mixed_bench_ctx *ctx = arg;

    return ctx->ready == MIXED_TASKS;
}

static bool go_ready(void *arg)
{
    struct mixed_bench_ctx *ctx = arg;

    return ctx->go != 0U;
}

static bool done_ready(void *arg)
{
    struct mixed_bench_ctx *ctx = arg;

    return ctx->done == MIXED_TASKS;
}

static void mark_ready(void *arg)
{
    struct mixed_bench_ctx *ctx = arg;

    ctx->ready++;
}

static void set_go(void *arg)
{
    struct mixed_bench_ctx *ctx = arg;

    ctx->go = 1U;
}

static void mark_done(void *arg)
{
    struct mixed_bench_ctx *ctx = arg;

    ctx->done++;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void park_forever(struct mixed_bench_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("rwmixed: park condition became true");
    panic("rwmixed: parked task returned");
}

static void mixed_read_lock(struct mixed_bench_ctx *ctx, enum mixed_kind kind)
{
    if (kind == MIXED_MUTEX)
        kt_mutex_lock(&ctx->mutex);
    else
        kt_rwlock_read_lock(&ctx->rwlock);
}

static void mixed_read_unlock(struct mixed_bench_ctx *ctx, enum mixed_kind kind)
{
    if (kind == MIXED_MUTEX)
        kt_mutex_unlock(&ctx->mutex);
    else
        kt_rwlock_read_unlock(&ctx->rwlock);
}

static void mixed_write_lock(struct mixed_bench_ctx *ctx, enum mixed_kind kind)
{
    if (kind == MIXED_MUTEX)
        kt_mutex_lock(&ctx->mutex);
    else
        kt_rwlock_write_lock(&ctx->rwlock);
}

static void mixed_write_unlock(struct mixed_bench_ctx *ctx, enum mixed_kind kind)
{
    if (kind == MIXED_MUTEX)
        kt_mutex_unlock(&ctx->mutex);
    else
        kt_rwlock_write_unlock(&ctx->rwlock);
}

static bool mixed_lock_clean(struct mixed_bench_ctx *ctx, enum mixed_kind kind)
{
    if (kind == MIXED_MUTEX)
        return ctx->mutex.owner == NULL &&
               kt_list_is_empty(&ctx->mutex.waiters) &&
               ctx->mutex.lock.lock == 0U;
    return ctx->rwlock.readers == 0U && ctx->rwlock.writer == NULL &&
           !ctx->rwlock.writer_handoff &&
           kt_list_is_empty(&ctx->rwlock.reader_waiters) &&
           kt_list_is_empty(&ctx->rwlock.writer_waiters) &&
           ctx->rwlock.lock.lock == 0U;
}

static void mixed_reader_entry(void *arg)
{
    struct mixed_bench_arg *worker = arg;
    struct mixed_bench_ctx *ctx = worker->ctx;

    if (this_cpu()->cpu_index != worker->cpu)
        panic("rwmixed: reader %u on wrong cpu", worker->index);

    kt_wait_queue_signal_all(&ctx->ready_wq, mark_ready, ctx);
    if (!kt_wait_queue_wait(&ctx->go_wq, go_ready, ctx, 0U))
        panic("rwmixed: go wait timed out");

    for (uint32_t i = 0U; i < MIXED_READ_ITERS; i++) {
        mixed_read_lock(ctx, worker->kind);
        (void)ctx->shared;
        kt_sched_yield();
        mixed_read_unlock(ctx, worker->kind);
    }

    kt_wait_queue_signal_all(&ctx->done_wq, mark_done, ctx);
    park_forever(ctx);
}

static void mixed_writer_entry(void *arg)
{
    struct mixed_bench_arg *worker = arg;
    struct mixed_bench_ctx *ctx = worker->ctx;

    if (this_cpu()->cpu_index != worker->cpu)
        panic("rwmixed: writer on wrong cpu");

    kt_wait_queue_signal_all(&ctx->ready_wq, mark_ready, ctx);
    if (!kt_wait_queue_wait(&ctx->go_wq, go_ready, ctx, 0U))
        panic("rwmixed: go wait timed out");

    for (uint32_t i = 0U; i < MIXED_WRITE_ITERS; i++) {
        mixed_write_lock(ctx, worker->kind);
        ctx->shared++;
        kt_sched_yield();
        mixed_write_unlock(ctx, worker->kind);
    }

    kt_wait_queue_signal_all(&ctx->done_wq, mark_done, ctx);
    park_forever(ctx);
}

static uint64_t mixed_run_one(struct mixed_bench_ctx *ctx, enum mixed_kind kind)
{
    const char *label = kind == MIXED_MUTEX ? "mutex" : "rwlock";
    struct mixed_bench_arg *args =
        mixed_args[kind == MIXED_MUTEX ? 0U : 1U];
    uint64_t start_ns;
    uint64_t end_ns;
    uint64_t elapsed;
    uint64_t total_ops =
        (uint64_t)MIXED_READERS * MIXED_READ_ITERS + MIXED_WRITE_ITERS;

    ctx->ready = 0U;
    ctx->go = 0U;
    ctx->done = 0U;
    ctx->shared = 0U;
    if (kind == MIXED_MUTEX)
        kt_mutex_init(&ctx->mutex);
    else
        kt_rwlock_init(&ctx->rwlock);

    for (uint32_t i = 0U; i < MIXED_TASKS; i++) {
        args[i].ctx = ctx;
        args[i].kind = kind;
        args[i].cpu = i;
        args[i].index = i;
        args[i].writer = i >= MIXED_READERS;
        ctx->workers[i] = kt_task_create_on(
            i, args[i].writer ? mixed_writer_entry : mixed_reader_entry,
            &args[i], args[i].writer ? "rwmixed-writer" : "rwmixed-reader");
        if (ctx->workers[i] == NULL)
            panic("rwmixed: worker %u task creation failed", i);
    }
    for (uint32_t i = 0U; i < MIXED_TASKS; i++)
        kt_sched_enqueue(ctx->workers[i]);

    if (!kt_wait_queue_wait(&ctx->ready_wq, ready_ready, ctx, MIXED_TIMEOUT))
        panic("rwmixed: ready wait timed out");

    start_ns = kt_time_now_ns();
    kt_wait_queue_signal_all(&ctx->go_wq, set_go, ctx);
    if (!kt_wait_queue_wait(&ctx->done_wq, done_ready, ctx, MIXED_TIMEOUT))
        panic("rwmixed: done wait timed out");
    end_ns = kt_time_now_ns();

    if (ctx->done != MIXED_TASKS)
        panic("rwmixed: done=%u", ctx->done);
    if (end_ns <= start_ns)
        panic("rwmixed: elapsed time did not advance");
    elapsed = end_ns - start_ns;
    if (ctx->shared != MIXED_WRITE_ITERS)
        panic("rwmixed: shared=%u expected=%u", ctx->shared,
              MIXED_WRITE_ITERS);
    if (!mixed_lock_clean(ctx, kind))
        panic("rwmixed: %s left inconsistent", label);

    console_printf("bench-mixed: lock=%s readers=%u writer=%u "
                   "reader_iters=%u writer_iters=%u total_ops=%llu "
                   "elapsed_ns=%llu ns_per_op=%llu ops_per_sec=%llu\n",
                   label, MIXED_READERS, MIXED_WRITERS,
                   MIXED_READ_ITERS, MIXED_WRITE_ITERS,
                   (unsigned long long)total_ops,
                   (unsigned long long)elapsed,
                   (unsigned long long)(elapsed / total_ops),
                   (unsigned long long)((total_ops * 1000000000ULL) / elapsed));
    console_printf("TEST PASS: rwlock-mixed-bench-%s\n", label);
    return elapsed;
}

static void mixed_controller_entry(void *arg)
{
    struct mixed_bench_ctx *ctx = arg;
    uint64_t mutex_ns;
    uint64_t rwlock_ns;

    if (this_cpu()->cpu_index != 0U)
        panic("rwmixed: controller is not on cpu 0");
    if (ctx->go != 0U || ctx->done != 0U)
        panic("rwmixed: controller state is not clean");

    mutex_ns = mixed_run_one(ctx, MIXED_MUTEX);
    rwlock_ns = mixed_run_one(ctx, MIXED_RWLOCK);

    console_printf("bench-mixed: compare mutex_ns=%llu rwlock_ns=%llu "
                   "speedup_x100=%llu\n",
                   (unsigned long long)mutex_ns,
                   (unsigned long long)rwlock_ns,
                   (unsigned long long)((mutex_ns * 100ULL) / rwlock_ns));
    console_write("TEST PASS: rwlock-mixed-bench\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_rwlock_mixed_bench(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS != 4U)
        panic("rwlock-mixed-bench selftest requires SMP=4");
    if (arch_irq_enabled())
        panic("rwlock-mixed-bench selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_cpus[i].online || kt_cpus[i].idle_task == NULL)
            panic("rwmixed: cpu %u scheduler is not ready", i);
    }

    kt_wait_queue_init(&mixed_bench_ctx.ready_wq);
    kt_wait_queue_init(&mixed_bench_ctx.go_wq);
    kt_wait_queue_init(&mixed_bench_ctx.done_wq);
    kt_wait_queue_init(&mixed_bench_ctx.park_wq);
    mixed_bench_ctx.ready = 0U;
    mixed_bench_ctx.go = 0U;
    mixed_bench_ctx.done = 0U;
    mixed_bench_ctx.shared = 0U;

    controller = kt_task_create_on(0U, mixed_controller_entry,
                                   &mixed_bench_ctx, "rwmixed-main");
    if (controller == NULL)
        panic("rwmixed: controller task creation failed");

    kt_sched_enqueue(controller);
    kt_sched_schedule();
    cpu_idle_loop();
}
