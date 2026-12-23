#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "kt/kernel_cpu.h"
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
 * kt_rwlock 语义测试。
 *
 * 覆盖：
 *   - trylock 的基本互斥；
 *   - 四个 reader 同时持有读锁（屏障保证同时性）；
 *   - writer 等待 reader 时，新 reader 因 writer 优先而阻塞；
 *   - 最后一个 reader 释放后唤醒 writer；
 *   - writer 释放后唤醒等待的 reader；
 *   - 锁状态在测试结束时回到空闲。
 *
 * 不测试递归读、读锁升级、写锁降级或 PI，因为这些不在当前契约内。
 */
#define RW_READERS 4U
#define RW_TIMEOUT_TICKS 500U

struct rw_test_ctx;

struct rw_concurrency_arg {
    struct rw_test_ctx *ctx;
    uint32_t cpu;
    uint32_t index;
};

struct rw_test_ctx {
    kt_rwlock_t lock;
    kt_wait_queue_t park_wq;

    kt_wait_queue_t readers_go_wq;
    kt_wait_queue_t release_readers_wq;
    kt_wait_queue_t active_wq;
    kt_wait_queue_t readers_done_wq;

    kt_wait_queue_t holder_go_wq;
    kt_wait_queue_t holder_locked_wq;
    kt_wait_queue_t release_holder_wq;

    kt_wait_queue_t writer_go_wq;
    kt_wait_queue_t writer_started_wq;
    kt_wait_queue_t writer_acquired_wq;
    kt_wait_queue_t release_writer_wq;

    kt_wait_queue_t reader_go_wq;
    kt_wait_queue_t reader_started_wq;
    kt_wait_queue_t reader_acquired_wq;
    kt_wait_queue_t release_reader_wq;
    kt_wait_queue_t reader_done_wq;

    volatile uint32_t readers_go;
    volatile uint32_t release_readers;
    uint32_t active_readers;
    uint32_t readers_done;

    volatile uint32_t holder_go;
    volatile uint32_t holder_locked;
    volatile uint32_t release_holder;

    volatile uint32_t writer_go;
    volatile uint32_t writer_started;
    volatile uint32_t writer_acquired;
    volatile uint32_t release_writer;

    volatile uint32_t reader_go;
    volatile uint32_t reader_started;
    volatile uint32_t reader_acquired;
    volatile uint32_t release_reader;
    volatile uint32_t reader_done;

    struct kt_task *controller;
    struct kt_task *readers[RW_READERS];
    struct kt_task *holder;
    struct kt_task *writer;
    struct kt_task *reader;
};

static struct rw_test_ctx rw_ctx;
static struct rw_concurrency_arg rw_reader_args[RW_READERS];

static bool flag_is_set(void *arg)
{
    volatile uint32_t *flag = arg;

    return *flag != 0U;
}

static void set_flag(void *arg)
{
    volatile uint32_t *flag = arg;

    *flag = 1U;
}

static bool wait_flag(kt_wait_queue_t *wq, volatile uint32_t *flag,
                      uint32_t timeout_ticks)
{
    return kt_wait_queue_wait(wq, flag_is_set, (void *)flag, timeout_ticks);
}

static void signal_flag(kt_wait_queue_t *wq, volatile uint32_t *flag)
{
    kt_wait_queue_signal_all(wq, set_flag, (void *)flag);
}

static bool active_ready(void *arg)
{
    struct rw_test_ctx *ctx = arg;

    return kt_atomic_load_acquire_u32(&ctx->active_readers) == RW_READERS;
}

static bool readers_done_ready(void *arg)
{
    struct rw_test_ctx *ctx = arg;

    return kt_atomic_load_acquire_u32(&ctx->readers_done) == RW_READERS;
}

static bool rwlock_is_clean(struct rw_test_ctx *ctx)
{
    return ctx->lock.readers == 0U && ctx->lock.writer == NULL &&
           !ctx->lock.writer_handoff &&
           kt_list_is_empty(&ctx->lock.reader_waiters) &&
           kt_list_is_empty(&ctx->lock.writer_waiters) &&
           ctx->lock.lock.lock == 0U;
}

static bool task_is_blocked(struct kt_task *task)
{
    uint32_t cpu = task->cpu.affinity;
    uint64_t flags;
    bool blocked;

    if (cpu >= KT_CONFIG_SMP_CPUS)
        panic("rwlock: task %u has invalid affinity %u", task->id, cpu);
    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[cpu].rq_lock);
    blocked = task->state == KT_TASK_STATE_BLOCKED && !task->cpu.on_cpu;
    kt_spin_unlock(&kt_cpus[cpu].rq_lock);
    arch_irq_restore(flags);
    return blocked;
}

static bool wait_task_blocked(struct kt_task *task, uint32_t timeout_ticks)
{
    uint32_t deadline = kt_timer_ticks_current() + timeout_ticks;

    while (!task_is_blocked(task)) {
        if (kt_timer_tick_reached(kt_timer_ticks_current(), deadline))
            return false;
        kt_task_sleep_ticks(1U);
    }
    return true;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void park_forever(struct rw_test_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("rwlock: park condition became true");
    panic("rwlock: parked task returned");
}

static void rw_concurrency_reader_entry(void *arg)
{
    struct rw_concurrency_arg *reader = arg;
    struct rw_test_ctx *ctx = reader->ctx;

    if (this_cpu()->cpu_index != reader->cpu)
        panic("rwlock: concurrency reader %u on wrong cpu", reader->index);

    if (!wait_flag(&ctx->readers_go_wq, &ctx->readers_go, 0U))
        panic("rwlock: readers-go wait timed out");

    kt_rwlock_read_lock(&ctx->lock);
    kt_atomic_fetch_add_u32(&ctx->active_readers, 1U);
    kt_wait_queue_signal_all(&ctx->active_wq, NULL, NULL);

    if (!wait_flag(&ctx->release_readers_wq, &ctx->release_readers, 0U))
        panic("rwlock: release-readers wait timed out");

    kt_atomic_fetch_add_u32(&ctx->active_readers, 0xFFFFFFFFU);
    kt_rwlock_read_unlock(&ctx->lock);
    kt_atomic_fetch_add_u32(&ctx->readers_done, 1U);
    kt_wait_queue_signal_all(&ctx->readers_done_wq, NULL, NULL);
    park_forever(ctx);
}

static void rw_holder_entry(void *arg)
{
    struct rw_test_ctx *ctx = arg;

    if (!wait_flag(&ctx->holder_go_wq, &ctx->holder_go, 0U))
        panic("rwlock: holder-go wait timed out");

    kt_rwlock_read_lock(&ctx->lock);
    signal_flag(&ctx->holder_locked_wq, &ctx->holder_locked);

    if (!wait_flag(&ctx->release_holder_wq, &ctx->release_holder, 0U))
        panic("rwlock: release-holder wait timed out");

    kt_rwlock_read_unlock(&ctx->lock);
    park_forever(ctx);
}

static void rw_writer_entry(void *arg)
{
    struct rw_test_ctx *ctx = arg;

    if (!wait_flag(&ctx->writer_go_wq, &ctx->writer_go, 0U))
        panic("rwlock: writer-go wait timed out");

    signal_flag(&ctx->writer_started_wq, &ctx->writer_started);
    kt_rwlock_write_lock(&ctx->lock);
    signal_flag(&ctx->writer_acquired_wq, &ctx->writer_acquired);

    if (!wait_flag(&ctx->release_writer_wq, &ctx->release_writer, 0U))
        panic("rwlock: release-writer wait timed out");

    kt_rwlock_write_unlock(&ctx->lock);
    park_forever(ctx);
}

static void rw_reader_entry(void *arg)
{
    struct rw_test_ctx *ctx = arg;

    if (!wait_flag(&ctx->reader_go_wq, &ctx->reader_go, 0U))
        panic("rwlock: reader-go wait timed out");

    signal_flag(&ctx->reader_started_wq, &ctx->reader_started);
    kt_rwlock_read_lock(&ctx->lock);
    signal_flag(&ctx->reader_acquired_wq, &ctx->reader_acquired);

    if (!wait_flag(&ctx->release_reader_wq, &ctx->release_reader, 0U))
        panic("rwlock: release-reader wait timed out");

    kt_rwlock_read_unlock(&ctx->lock);
    signal_flag(&ctx->reader_done_wq, &ctx->reader_done);
    park_forever(ctx);
}

static void rw_controller_entry(void *arg)
{
    struct rw_test_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("rwlock: controller is not on cpu 0");

    /* trylock 互斥。 */
    if (!kt_rwlock_read_trylock(&ctx->lock))
        panic("rwlock: read_trylock failed on idle lock");
    if (kt_rwlock_write_trylock(&ctx->lock))
        panic("rwlock: write_trylock succeeded with reader");
    kt_rwlock_read_unlock(&ctx->lock);
    if (!kt_rwlock_write_trylock(&ctx->lock))
        panic("rwlock: write_trylock failed on idle lock");
    if (kt_rwlock_read_trylock(&ctx->lock))
        panic("rwlock: read_trylock succeeded with writer");
    kt_rwlock_write_unlock(&ctx->lock);
    if (!rwlock_is_clean(ctx))
        panic("rwlock: lock not clean after trylock");
    console_write("TEST PASS: rwlock-trylock\n");

    /* 四个 reader 必须能同时持有读锁。 */
    signal_flag(&ctx->readers_go_wq, &ctx->readers_go);
    if (!kt_wait_queue_wait(&ctx->active_wq, active_ready, ctx,
                            RW_TIMEOUT_TICKS))
        panic("rwlock: readers did not become concurrent");
    signal_flag(&ctx->release_readers_wq, &ctx->release_readers);
    if (!kt_wait_queue_wait(&ctx->readers_done_wq, readers_done_ready, ctx,
                            RW_TIMEOUT_TICKS))
        panic("rwlock: readers did not finish");
    if (!rwlock_is_clean(ctx))
        panic("rwlock: lock not clean after readers");
    console_write("TEST PASS: rwlock-reader-concurrency\n");

    /*
     * 读者持有读锁；writer 等待后，新 reader 必须因 writer 优先而阻塞。
     * 释放最后一个读者后 writer 获得锁；writer 释放后 reader 才能继续。
     */
    signal_flag(&ctx->holder_go_wq, &ctx->holder_go);
    if (!wait_flag(&ctx->holder_locked_wq, &ctx->holder_locked,
                   RW_TIMEOUT_TICKS))
        panic("rwlock: holder did not acquire read lock");

    signal_flag(&ctx->writer_go_wq, &ctx->writer_go);
    if (!wait_flag(&ctx->writer_started_wq, &ctx->writer_started,
                   RW_TIMEOUT_TICKS))
        panic("rwlock: writer did not start");
    if (!wait_task_blocked(ctx->writer, RW_TIMEOUT_TICKS))
        panic("rwlock: writer did not block on read lock");
    if (kt_rwlock_read_trylock(&ctx->lock))
        panic("rwlock: read_trylock bypassed a waiting writer");

    signal_flag(&ctx->reader_go_wq, &ctx->reader_go);
    if (!wait_flag(&ctx->reader_started_wq, &ctx->reader_started,
                   RW_TIMEOUT_TICKS))
        panic("rwlock: reader did not start");
    if (!wait_task_blocked(ctx->reader, RW_TIMEOUT_TICKS))
        panic("rwlock: reader did not block behind waiting writer");

    signal_flag(&ctx->release_holder_wq, &ctx->release_holder);
    if (!wait_flag(&ctx->writer_acquired_wq, &ctx->writer_acquired,
                   RW_TIMEOUT_TICKS))
        panic("rwlock: writer was not woken by last reader");
    if (ctx->reader_acquired != 0U || !task_is_blocked(ctx->reader))
        panic("rwlock: reader bypassed waiting writer");
    if (ctx->lock.writer != ctx->writer || ctx->lock.readers != 0U)
        panic("rwlock: writer state is wrong");

    signal_flag(&ctx->release_writer_wq, &ctx->release_writer);
    if (!wait_flag(&ctx->reader_acquired_wq, &ctx->reader_acquired,
                   RW_TIMEOUT_TICKS))
        panic("rwlock: reader was not woken by writer");
    if (ctx->lock.writer != NULL || ctx->lock.readers != 1U)
        panic("rwlock: reader state after writer release is wrong");

    signal_flag(&ctx->release_reader_wq, &ctx->release_reader);
    if (!wait_flag(&ctx->reader_done_wq, &ctx->reader_done,
                   RW_TIMEOUT_TICKS))
        panic("rwlock: reader did not finish");
    if (!rwlock_is_clean(ctx))
        panic("rwlock: lock not clean after writer test");
    console_write("TEST PASS: rwlock-writer-preference\n");

    for (uint32_t i = 0U; i < RW_READERS; i++) {
        if (!kt_task_check_canary(ctx->readers[i]))
            panic("rwlock: reader %u canary corrupted", i);
    }
    if (!kt_task_check_canary(ctx->holder) ||
        !kt_task_check_canary(ctx->writer) ||
        !kt_task_check_canary(ctx->reader))
        panic("rwlock: writer test canary corrupted");
    console_write("TEST PASS: rwlock\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_rwlock(void)
{
    if (KT_CONFIG_SMP_CPUS < 4U)
        panic("rwlock selftest requires SMP>=4");
    if (arch_irq_enabled())
        panic("rwlock selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_cpus[i].online || kt_cpus[i].idle_task == NULL)
            panic("rwlock: cpu %u scheduler is not ready", i);
    }

    kt_wait_queue_init(&rw_ctx.park_wq);
    kt_wait_queue_init(&rw_ctx.readers_go_wq);
    kt_wait_queue_init(&rw_ctx.release_readers_wq);
    kt_wait_queue_init(&rw_ctx.active_wq);
    kt_wait_queue_init(&rw_ctx.readers_done_wq);
    kt_wait_queue_init(&rw_ctx.holder_go_wq);
    kt_wait_queue_init(&rw_ctx.holder_locked_wq);
    kt_wait_queue_init(&rw_ctx.release_holder_wq);
    kt_wait_queue_init(&rw_ctx.writer_go_wq);
    kt_wait_queue_init(&rw_ctx.writer_started_wq);
    kt_wait_queue_init(&rw_ctx.writer_acquired_wq);
    kt_wait_queue_init(&rw_ctx.release_writer_wq);
    kt_wait_queue_init(&rw_ctx.reader_go_wq);
    kt_wait_queue_init(&rw_ctx.reader_started_wq);
    kt_wait_queue_init(&rw_ctx.reader_acquired_wq);
    kt_wait_queue_init(&rw_ctx.release_reader_wq);
    kt_wait_queue_init(&rw_ctx.reader_done_wq);
    kt_rwlock_init(&rw_ctx.lock);

    rw_ctx.readers_go = 0U;
    rw_ctx.release_readers = 0U;
    rw_ctx.active_readers = 0U;
    rw_ctx.readers_done = 0U;
    rw_ctx.holder_go = 0U;
    rw_ctx.holder_locked = 0U;
    rw_ctx.release_holder = 0U;
    rw_ctx.writer_go = 0U;
    rw_ctx.writer_started = 0U;
    rw_ctx.writer_acquired = 0U;
    rw_ctx.release_writer = 0U;
    rw_ctx.reader_go = 0U;
    rw_ctx.reader_started = 0U;
    rw_ctx.reader_acquired = 0U;
    rw_ctx.release_reader = 0U;
    rw_ctx.reader_done = 0U;

    rw_ctx.controller = kt_task_create_on(
        0U, rw_controller_entry, &rw_ctx, "rw-main");
    if (rw_ctx.controller == NULL)
        panic("rwlock: controller task creation failed");

    for (uint32_t i = 0U; i < RW_READERS; i++) {
        rw_reader_args[i].ctx = &rw_ctx;
        rw_reader_args[i].cpu = i;
        rw_reader_args[i].index = i;
        rw_ctx.readers[i] = kt_task_create_on(
            i, rw_concurrency_reader_entry, &rw_reader_args[i], "rw-reader");
        if (rw_ctx.readers[i] == NULL)
            panic("rwlock: concurrency reader %u task creation failed", i);
    }

    rw_ctx.holder = kt_task_create_on(1U, rw_holder_entry, &rw_ctx,
                                      "rw-holder");
    rw_ctx.writer = kt_task_create_on(2U, rw_writer_entry, &rw_ctx,
                                      "rw-writer");
    rw_ctx.reader = kt_task_create_on(3U, rw_reader_entry, &rw_ctx,
                                      "rw-reader-wait");
    if (rw_ctx.holder == NULL || rw_ctx.writer == NULL || rw_ctx.reader == NULL)
        panic("rwlock: writer test task creation failed");

    kt_sched_enqueue(rw_ctx.controller);
    for (uint32_t i = 0U; i < RW_READERS; i++)
        kt_sched_enqueue(rw_ctx.readers[i]);
    kt_sched_enqueue(rw_ctx.holder);
    kt_sched_enqueue(rw_ctx.writer);
    kt_sched_enqueue(rw_ctx.reader);

    kt_sched_schedule();
    cpu_idle_loop();
}
