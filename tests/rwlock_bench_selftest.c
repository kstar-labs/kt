#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "kt/list.h"
#include "kt/mutex.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/time.h"
#include "kt/timer.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

/*
 * rwlock 性能基线与后续 rwlock 对比的固定工作负载。
 *
 * 当前版本只实现 mutex 基线：四个 pinned reader 在同一把 mutex 下执行
 * read-only 临界区，临界区内主动 yield 以放大持有时间。实现 kt_rwlock
 * 后，同一文件会增加 rwlock backend，并使用完全相同的任务数、CPU 数、
 * 迭代次数和临界区比较。
 *
 * 性能结果只记录观测值，不作为硬编码的通过/失败阈值；功能正确性和
 * 校验和才是测试判定条件。
 */
#define RW_BENCH_CPUS       4U
#define RW_BENCH_READERS    4U
#define RW_BENCH_ITERS      5000U
#define RW_BENCH_VALUE      0x12345678ULL
#define RW_BENCH_YIELDS     1U

struct rw_bench_ctx {
    kt_wait_queue_t ready_wq;
    kt_wait_queue_t go_wq;
    kt_wait_queue_t done_wq;
    kt_wait_queue_t park_wq;

    volatile uint32_t ready;
    volatile uint32_t go;
    volatile uint32_t done;
    volatile uint64_t shared;

    kt_mutex_t lock;
    struct kt_task *readers[RW_BENCH_READERS];
};

struct rw_bench_reader_arg {
    struct rw_bench_ctx *ctx;
    uint32_t cpu;
    uint32_t index;
    volatile uint64_t checksum;
};

static struct rw_bench_ctx rw_bench_ctx;
static struct rw_bench_reader_arg rw_bench_args[RW_BENCH_READERS];

static bool ready_ready(void *arg)
{
    struct rw_bench_ctx *ctx = arg;

    return ctx->ready == RW_BENCH_READERS;
}

static void mark_ready(void *arg)
{
    struct rw_bench_ctx *ctx = arg;

    ctx->ready++;
}

static bool go_ready(void *arg)
{
    struct rw_bench_ctx *ctx = arg;

    return ctx->go != 0U;
}

static void set_go(void *arg)
{
    struct rw_bench_ctx *ctx = arg;

    ctx->go = 1U;
}

static bool done_ready(void *arg)
{
    struct rw_bench_ctx *ctx = arg;

    return ctx->done == RW_BENCH_READERS;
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
        kt_mutex_lock(&ctx->lock);
        sum += ctx->shared;
        for (uint32_t y = 0U; y < RW_BENCH_YIELDS; y++)
            kt_sched_yield();
        kt_mutex_unlock(&ctx->lock);
    }

    reader->checksum = sum;
    kt_wait_queue_signal_all(&ctx->done_wq, mark_done, ctx);
    park_forever(ctx);
}

static void rw_bench_controller_entry(void *arg)
{
    struct rw_bench_ctx *ctx = arg;
    uint64_t start_ns;
    uint64_t end_ns;
    uint64_t elapsed;
    uint64_t total_ops = (uint64_t)RW_BENCH_READERS * RW_BENCH_ITERS;

    if (this_cpu()->cpu_index != 0U)
        panic("rwbench: controller is not on cpu 0");
    if (ctx->go != 0U || ctx->done != 0U)
        panic("rwbench: controller state is not clean");

    if (!kt_wait_queue_wait(&ctx->ready_wq, ready_ready, ctx, 0U))
        panic("rwbench: ready wait timed out");

    start_ns = kt_time_now_ns();
    kt_wait_queue_signal_all(&ctx->go_wq, set_go, ctx);
    if (!kt_wait_queue_wait(&ctx->done_wq, done_ready, ctx, 0U))
        panic("rwbench: done wait timed out");
    end_ns = kt_time_now_ns();

    if (ctx->done != RW_BENCH_READERS)
        panic("rwbench: done=%u", ctx->done);
    if (end_ns <= start_ns)
        panic("rwbench: elapsed time did not advance");
    elapsed = end_ns - start_ns;

    for (uint32_t i = 0U; i < RW_BENCH_READERS; i++) {
        if (rw_bench_args[i].checksum !=
            (uint64_t)RW_BENCH_ITERS * RW_BENCH_VALUE)
            panic("rwbench: reader %u checksum=%llu", i,
                  (unsigned long long)rw_bench_args[i].checksum);
    }
    if (ctx->lock.owner != NULL || !kt_list_is_empty(&ctx->lock.waiters) ||
        ctx->lock.lock.lock != 0U)
        panic("rwbench: mutex left inconsistent");

    console_printf("bench: lock=mutex mode=read-only smp=%u readers=%u "
                   "iters=%u total_ops=%llu elapsed_ns=%llu ns_per_op=%llu "
                   "ops_per_sec=%llu\n",
                   RW_BENCH_CPUS, RW_BENCH_READERS, RW_BENCH_ITERS,
                   (unsigned long long)total_ops,
                   (unsigned long long)elapsed,
                   (unsigned long long)(elapsed / total_ops),
                   (unsigned long long)((total_ops * 1000000000ULL) / elapsed));
    console_write("TEST PASS: rwlock-bench-mutex\n");
    console_write("TEST PASS: rwlock-bench\n");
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
    kt_mutex_init(&rw_bench_ctx.lock);

    rw_bench_ctx.ready = 0U;
    rw_bench_ctx.go = 0U;
    rw_bench_ctx.done = 0U;
    rw_bench_ctx.shared = RW_BENCH_VALUE;

    controller = kt_task_create_on(0U, rw_bench_controller_entry, &rw_bench_ctx,
                                   "rwbench-main");
    if (controller == NULL)
        panic("rwbench: controller task creation failed");

    for (uint32_t i = 0U; i < RW_BENCH_READERS; i++) {
        rw_bench_args[i].ctx = &rw_bench_ctx;
        rw_bench_args[i].cpu = i;
        rw_bench_args[i].index = i;
        rw_bench_args[i].checksum = 0U;
        rw_bench_ctx.readers[i] = kt_task_create_on(
            i, rw_bench_reader_entry, &rw_bench_args[i], "rwbench-reader");
        if (rw_bench_ctx.readers[i] == NULL)
            panic("rwbench: reader %u task creation failed", i);
    }

    kt_sched_enqueue(controller);
    for (uint32_t i = 0U; i < RW_BENCH_READERS; i++)
        kt_sched_enqueue(rw_bench_ctx.readers[i]);

    kt_sched_schedule();
    cpu_idle_loop();
}
