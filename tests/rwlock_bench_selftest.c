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
 * rwlock 性能对比：同一 read-only 临界区分别由 mutex 和 kt_rwlock 保护。
 *
 * 固定参数：4 个 pinned reader、4 个 CPU、每个 reader 5000 次、临界区内
 * 一次 kt_sched_yield()。先运行 mutex 基线，再运行 rwlock，最后记录两者
 * 的 elapsed_ns 和比值。性能数据是观测值，不作为硬编码的通过/失败阈值。
 */
#define RW_BENCH_CPUS       4U
#define RW_BENCH_READERS    4U
#define RW_BENCH_ITERS      5000U
#define RW_BENCH_VALUE      0x12345678ULL
#define RW_BENCH_YIELDS     1U
#define RW_BENCH_TIMEOUT    2000U

enum rw_bench_kind {
    RW_BENCH_MUTEX = 0,
    RW_BENCH_RWLOCK = 1,
};

struct rw_bench_ctx;

struct rw_bench_reader_arg {
    struct rw_bench_ctx *ctx;
    enum rw_bench_kind kind;
    uint32_t cpu;
    uint32_t index;
    volatile uint64_t checksum;
};

struct rw_bench_ctx {
    kt_wait_queue_t ready_wq;
    kt_wait_queue_t go_wq;
    kt_wait_queue_t done_wq;
    kt_wait_queue_t park_wq;

    volatile uint32_t ready;
    volatile uint32_t go;
    volatile uint32_t done;
    volatile uint64_t shared;

    kt_mutex_t mutex;
    kt_rwlock_t rwlock;
    struct kt_task *readers[RW_BENCH_READERS];
};

static struct rw_bench_ctx rw_bench_ctx;
static struct rw_bench_reader_arg
    rw_bench_args[2][RW_BENCH_READERS];

static bool ready_ready(void *arg)
{
    struct rw_bench_ctx *ctx = arg;

    return ctx->ready == RW_BENCH_READERS;
}

static bool go_ready(void *arg)
{
    struct rw_bench_ctx *ctx = arg;

    return ctx->go != 0U;
}

static bool done_ready(void *arg)
{
    struct rw_bench_ctx *ctx = arg;

    return ctx->done == RW_BENCH_READERS;
}

static void mark_ready(void *arg)
{
    struct rw_bench_ctx *ctx = arg;

    ctx->ready++;
}

static void set_go(void *arg)
{
    struct rw_bench_ctx *ctx = arg;

    ctx->go = 1U;
}

static void mark_done(void *arg)
{
    struct rw_bench_ctx *ctx = arg;

    ctx->done++;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void park_forever(struct rw_bench_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("rwbench: park condition became true");
    panic("rwbench: parked task returned");
}

static void rw_bench_read_lock(struct rw_bench_ctx *ctx,
                               enum rw_bench_kind kind)
{
    if (kind == RW_BENCH_MUTEX)
        kt_mutex_lock(&ctx->mutex);
    else
        kt_rwlock_read_lock(&ctx->rwlock);
}

static void rw_bench_read_unlock(struct rw_bench_ctx *ctx,
                                 enum rw_bench_kind kind)
{
    if (kind == RW_BENCH_MUTEX)
        kt_mutex_unlock(&ctx->mutex);
    else
        kt_rwlock_read_unlock(&ctx->rwlock);
}

static bool rw_bench_lock_clean(struct rw_bench_ctx *ctx,
                                enum rw_bench_kind kind)
{
    if (kind == RW_BENCH_MUTEX)
        return ctx->mutex.owner == NULL &&
               kt_list_is_empty(&ctx->mutex.waiters) &&
               ctx->mutex.lock.lock == 0U;
    return ctx->rwlock.readers == 0U && ctx->rwlock.writer == NULL &&
           !ctx->rwlock.writer_handoff &&
           kt_list_is_empty(&ctx->rwlock.reader_waiters) &&
           kt_list_is_empty(&ctx->rwlock.writer_waiters) &&
           ctx->rwlock.lock.lock == 0U;
}

static void rw_bench_reader_entry(void *arg)
{
    struct rw_bench_reader_arg *reader = arg;
    struct rw_bench_ctx *ctx = reader->ctx;
    uint64_t sum = 0U;

    if (this_cpu()->cpu_index != reader->cpu)
        panic("rwbench: reader %u started on wrong cpu", reader->index);
    if (kt_sched_current()->cpu.affinity != reader->cpu)
        panic("rwbench: reader %u affinity mismatch", reader->index);

    kt_wait_queue_signal_all(&ctx->ready_wq, mark_ready, ctx);
    if (!kt_wait_queue_wait(&ctx->go_wq, go_ready, ctx, 0U))
        panic("rwbench: go wait timed out");

    for (uint32_t i = 0U; i < RW_BENCH_ITERS; i++) {
        rw_bench_read_lock(ctx, reader->kind);
        sum += ctx->shared;
        for (uint32_t y = 0U; y < RW_BENCH_YIELDS; y++)
            kt_sched_yield();
        rw_bench_read_unlock(ctx, reader->kind);
    }

    reader->checksum = sum;
    kt_wait_queue_signal_all(&ctx->done_wq, mark_done, ctx);
    park_forever(ctx);
}

static uint64_t rw_bench_run_one(struct rw_bench_ctx *ctx, enum rw_bench_kind kind)
{
    const char *label = kind == RW_BENCH_MUTEX ? "mutex" : "rwlock";
    struct rw_bench_reader_arg *args =
        rw_bench_args[kind == RW_BENCH_MUTEX ? 0U : 1U];
    uint64_t start_ns;
    uint64_t end_ns;
    uint64_t elapsed;
    uint64_t total_ops = (uint64_t)RW_BENCH_READERS * RW_BENCH_ITERS;

    ctx->ready = 0U;
    ctx->go = 0U;
    ctx->done = 0U;
    ctx->shared = RW_BENCH_VALUE;

    if (kind == RW_BENCH_MUTEX)
        kt_mutex_init(&ctx->mutex);
    else
        kt_rwlock_init(&ctx->rwlock);

    for (uint32_t i = 0U; i < RW_BENCH_READERS; i++) {
        args[i].ctx = ctx;
        args[i].kind = kind;
        args[i].cpu = i;
        args[i].index = i;
        args[i].checksum = 0U;
        ctx->readers[i] = kt_task_create_on(i, rw_bench_reader_entry,
                                            &args[i], "rwbench-reader");
        if (ctx->readers[i] == NULL)
            panic("rwbench: reader %u task creation failed", i);
    }
    for (uint32_t i = 0U; i < RW_BENCH_READERS; i++)
        kt_sched_enqueue(ctx->readers[i]);

    if (!kt_wait_queue_wait(&ctx->ready_wq, ready_ready, ctx,
                            RW_BENCH_TIMEOUT))
        panic("rwbench: ready wait timed out");

    start_ns = kt_time_now_ns();
    kt_wait_queue_signal_all(&ctx->go_wq, set_go, ctx);
    if (!kt_wait_queue_wait(&ctx->done_wq, done_ready, ctx,
                            RW_BENCH_TIMEOUT))
        panic("rwbench: done wait timed out");
    end_ns = kt_time_now_ns();

    if (ctx->done != RW_BENCH_READERS)
        panic("rwbench: done=%u", ctx->done);
    if (end_ns <= start_ns)
        panic("rwbench: elapsed time did not advance");
    elapsed = end_ns - start_ns;

    for (uint32_t i = 0U; i < RW_BENCH_READERS; i++) {
        if (args[i].checksum !=
            (uint64_t)RW_BENCH_ITERS * RW_BENCH_VALUE)
            panic("rwbench: reader %u checksum=%llu", i,
                  (unsigned long long)args[i].checksum);
    }
    if (!rw_bench_lock_clean(ctx, kind))
        panic("rwbench: %s left inconsistent", label);

    console_printf("bench: lock=%s mode=read-only smp=%u readers=%u "
                   "iters=%u total_ops=%llu elapsed_ns=%llu ns_per_op=%llu "
                   "ops_per_sec=%llu\n",
                   label, RW_BENCH_CPUS, RW_BENCH_READERS, RW_BENCH_ITERS,
                   (unsigned long long)total_ops,
                   (unsigned long long)elapsed,
                   (unsigned long long)(elapsed / total_ops),
                   (unsigned long long)((total_ops * 1000000000ULL) / elapsed));
    console_printf("TEST PASS: rwlock-bench-%s\n", label);
    return elapsed;
}

static void rw_bench_controller_entry(void *arg)
{
    struct rw_bench_ctx *ctx = arg;
    uint64_t mutex_ns;
    uint64_t rwlock_ns;

    if (this_cpu()->cpu_index != 0U)
        panic("rwbench: controller is not on cpu 0");
    if (ctx->go != 0U || ctx->done != 0U)
        panic("rwbench: controller state is not clean");

    mutex_ns = rw_bench_run_one(ctx, RW_BENCH_MUTEX);
    rwlock_ns = rw_bench_run_one(ctx, RW_BENCH_RWLOCK);

    console_printf("bench: compare read-only mutex_ns=%llu rwlock_ns=%llu "
                   "speedup_x100=%llu\n",
                   (unsigned long long)mutex_ns,
                   (unsigned long long)rwlock_ns,
                   (unsigned long long)((mutex_ns * 100ULL) / rwlock_ns));
    console_printf("TEST PASS: rwlock-bench\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_rwlock_bench(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS != RW_BENCH_CPUS)
        panic("rwlock-bench selftest requires SMP=4");
    if (arch_irq_enabled())
        panic("rwlock-bench selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0U; i < RW_BENCH_CPUS; i++) {
        if (!kt_cpus[i].online || kt_cpus[i].idle_task == NULL)
            panic("rwbench: cpu %u scheduler is not ready", i);
    }

    kt_wait_queue_init(&rw_bench_ctx.ready_wq);
    kt_wait_queue_init(&rw_bench_ctx.go_wq);
    kt_wait_queue_init(&rw_bench_ctx.done_wq);
    kt_wait_queue_init(&rw_bench_ctx.park_wq);
    rw_bench_ctx.ready = 0U;
    rw_bench_ctx.go = 0U;
    rw_bench_ctx.done = 0U;
    rw_bench_ctx.shared = RW_BENCH_VALUE;

    controller = kt_task_create_on(0U, rw_bench_controller_entry,
                                   &rw_bench_ctx, "rwbench-main");
    if (controller == NULL)
        panic("rwbench: controller task creation failed");

    kt_sched_enqueue(controller);
    kt_sched_schedule();
    cpu_idle_loop();
}
