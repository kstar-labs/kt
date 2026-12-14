#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "list.h"
#include "mutex.h"
#include "panic.h"
#include "platform.h"
#include "preempt.h"
#include "sched.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"
#include "waitqueue.h"
#include "types.h"

#define WAIT_TEST_ITERS      128U
#define MUTEX_TEST_ITERS     64U
#define WAIT_TIMEOUT_TICKS   8U
#define SLEEP_TEST_TICKS     8U

struct phase6_ctx {
    wait_queue_t timeout_wq;
    wait_queue_t item_wq;
    wait_queue_t wait_done_wq;
    wait_queue_t mutex_done_wq;
    wait_queue_t park_wq;
    wait_queue_t race_wq;
    mutex_t test_mutex;

    volatile uint32_t produced;
    volatile uint32_t consumed;
    volatile uint32_t wait_done;
    volatile uint32_t mutex_done;
    volatile uint32_t mutex_counter;

    struct task *consumer;
    struct task *worker1;
    struct task *worker2;
    struct task *main_task;
};

static struct phase6_ctx wait_ctx;

static uint32_t read_ticks(void)
{
    return atomic_load_acquire_u32(&this_cpu()->timer_ticks);
}

static bool item_ready(void *arg)
{
    struct phase6_ctx *ctx = arg;

    return ctx->produced > ctx->consumed;
}

static void produce_one(void *arg)
{
    struct phase6_ctx *ctx = arg;

    ctx->produced++;
}

static void consume_one(void *arg)
{
    struct phase6_ctx *ctx = arg;

    ctx->consumed++;
}

static bool wait_done_ready(void *arg)
{
    struct phase6_ctx *ctx = arg;

    return ctx->wait_done != 0U;
}

static void mark_wait_done(void *arg)
{
    struct phase6_ctx *ctx = arg;

    ctx->wait_done = 1U;
}

static bool mutex_done_ready(void *arg)
{
    struct phase6_ctx *ctx = arg;

    return ctx->mutex_done == 2U;
}

static void mark_mutex_done(void *arg)
{
    struct phase6_ctx *ctx = arg;

    ctx->mutex_done++;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void park_forever(struct phase6_ctx *ctx)
{
    if (wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("phase6: park condition became true");
}

static void wait_consumer_entry(void *arg)
{
    struct phase6_ctx *ctx = arg;

    for (uint32_t i = 0; i < WAIT_TEST_ITERS; i++) {
        if (!wait_queue_wait(&ctx->item_wq, item_ready, ctx, 0U))
            panic("phase6: item wait timed out");
        wait_queue_update(&ctx->item_wq, consume_one, ctx);
    }

    wait_queue_signal_all(&ctx->wait_done_wq, mark_wait_done, ctx);
    park_forever(ctx);
    panic("phase6: consumer returned from park");
}

static void mutex_worker_entry(void *arg)
{
    struct phase6_ctx *ctx = arg;

    for (uint32_t i = 0; i < MUTEX_TEST_ITERS; i++) {
        uint32_t value;

        mutex_lock(&ctx->test_mutex);
        /*
         * Read-yield-write on purpose: without mutual exclusion the other
         * worker can read the same value while this one is switched out and
         * the final count loses updates.
         */
        value = ctx->mutex_counter;
        sched_yield();
        ctx->mutex_counter = value + 1U;
        mutex_unlock(&ctx->test_mutex);
        sched_yield();
    }

    wait_queue_signal_all(&ctx->mutex_done_wq, mark_mutex_done, ctx);
    park_forever(ctx);
    panic("phase6: mutex worker returned from park");
}

/*
 * Deterministic version of the "wakeup before the actual schedule" window:
 * prepare state+wait_node while holding the queue lock, then a separate
 * signaler removes the waiter and wakes the task while it is still on_cpu.
 * task_block()/the scheduler must resolve wake_pending and return to the
 * task without sleeping or losing the wakeup.
 */
static void prepare_self_wake_race(struct phase6_ctx *ctx)
{
    struct task *cur = sched_current();
    uint64_t flags;

    spin_lock_irqsave(&ctx->race_wq.lock, &flags);
    if (cur->state != TASK_STATE_RUNNING || cur->wait.queue != NULL)
        panic("phase6: bad task state before race test");
    cur->state = TASK_STATE_BLOCKED;
    cur->cpu.wake_pending = false;
    cur->wait.queue = &ctx->race_wq;
    cur->wait.timed = false;
    cur->wait.deadline_ticks = 0U;
    list_insert_last(&ctx->race_wq.waiters, &cur->links.wait);
    spin_unlock_irqrestore(&ctx->race_wq.lock, flags);

    /* Signaler path: remove the waiter, then wake the still-on_cpu task. */
    spin_lock_irqsave(&ctx->race_wq.lock, &flags);
    if (!list_contains(&ctx->race_wq.waiters, &cur->links.wait))
        panic("phase6: race waiter missing");
    list_delete(&ctx->race_wq.waiters, &cur->links.wait);
    cur->wait.queue = NULL;
    cur->wait.timed = false;
    cur->wait.deadline_ticks = 0U;
    task_unblock(cur);
    spin_unlock_irqrestore(&ctx->race_wq.lock, flags);

    if (!cur->cpu.wake_pending)
        panic("phase6: wake_pending was not recorded");
}

static void test_wake_before_block(struct phase6_ctx *ctx)
{
    struct task *cur = sched_current();

    /*
     * Round 1: the wake arrives before task_block(); it must enter the
     * scheduler, have wake_pending resolved there, and return without losing
     * the wakeup.
     */
    prepare_self_wake_race(ctx);
    task_block();
    if (cur->state != TASK_STATE_RUNNING || cur->cpu.wake_pending)
        panic("phase6: wake-before-block was lost");
    if (!list_is_empty(&ctx->race_wq.waiters))
        panic("phase6: race wait queue not empty");

    /*
     * Round 2: simulate a trap-return scheduling point before task_block().
     * The scheduler's BLOCKED+wake_pending path must requeue/cancel instead
     * of leaving the woken task asleep.
     */
    prepare_self_wake_race(ctx);
    sched_schedule();
    if (cur->state != TASK_STATE_RUNNING || cur->cpu.wake_pending)
        panic("phase6: scheduler lost wake_pending");
    if (!list_is_empty(&ctx->race_wq.waiters))
        panic("phase6: race wait queue not empty after scheduler");
}

static void wait_main_entry(void *arg)
{
    struct phase6_ctx *ctx = arg;
    struct cpu *cpu = this_cpu();
    uint32_t start;
    uint32_t elapsed;
    uint64_t flags;

    /* 1. Wait-queue timeout wakes the task with a false condition. */
    start = read_ticks();
    if (wait_queue_wait(&ctx->timeout_wq, never_ready, ctx,
                        WAIT_TIMEOUT_TICKS))
        panic("phase6: false condition returned true");
    elapsed = read_ticks() - start;
    if (elapsed < WAIT_TIMEOUT_TICKS)
        panic("phase6: wait timeout fired too early (%u < %u)", elapsed,
              WAIT_TIMEOUT_TICKS);
    if (!list_is_empty(&ctx->timeout_wq.waiters))
        panic("phase6: timeout waiter was left on the queue");
    if (ctx->main_task->wait.queue != NULL || ctx->main_task->wait.timed ||
        ctx->main_task->wait.deadline_ticks != 0U)
        panic("phase6: main task timeout state leaked");

    /* 2. Plain tick sleep with no wait queue. */
    start = read_ticks();
    task_sleep_ticks(SLEEP_TEST_TICKS);
    elapsed = read_ticks() - start;
    if (elapsed < SLEEP_TEST_TICKS)
        panic("phase6: sleep returned too early (%u < %u)", elapsed,
              SLEEP_TEST_TICKS);
    if (ctx->main_task->wait.timed || ctx->main_task->wait.deadline_ticks != 0U)
        panic("phase6: sleep deadline leaked");

    /* 3. The wakeup-between-prepare-and-schedule window. */
    test_wake_before_block(ctx);

    /* 4. Alternating producer/consumer; every item must wake the waiter. */
    for (uint32_t i = 0; i < WAIT_TEST_ITERS; i++) {
        wait_queue_signal_all(&ctx->item_wq, produce_one, ctx);
        sched_yield();
    }

    if (!wait_queue_wait(&ctx->wait_done_wq, wait_done_ready, ctx, 0U))
        panic("phase6: wait-done condition timed out");
    if (ctx->produced != WAIT_TEST_ITERS || ctx->consumed != WAIT_TEST_ITERS)
        panic("phase6: lost wait item produced=%u consumed=%u", ctx->produced,
              ctx->consumed);
    if (ctx->wait_done != 1U)
        panic("phase6: consumer done marker missing");

    /* 5. Two tasks hammer a shared counter under a mutex. */
    flags = arch_irq_save();
    sched_enqueue(ctx->worker1);
    sched_enqueue(ctx->worker2);
    arch_irq_restore(flags);

    if (!wait_queue_wait(&ctx->mutex_done_wq, mutex_done_ready, ctx, 0U))
        panic("phase6: mutex-done condition timed out");
    if (ctx->mutex_done != 2U)
        panic("phase6: mutex workers done=%u", ctx->mutex_done);
    if (ctx->mutex_counter != 2U * MUTEX_TEST_ITERS)
        panic("phase6: mutex counter=%u, expected %u", ctx->mutex_counter,
              2U * MUTEX_TEST_ITERS);
    if (ctx->test_mutex.owner != NULL ||
        !list_is_empty(&ctx->test_mutex.waiters) ||
        ctx->test_mutex.lock.lock != 0U)
        panic("phase6: mutex left inconsistent");

    if (!arch_irq_enabled())
        panic("phase6: interrupts disabled at completion");
    if (!preemptible())
        panic("phase6: main task is not preemptible");
    if (sched_current() != ctx->main_task ||
        ctx->main_task->preempt_count != 0U ||
        ctx->main_task->state != TASK_STATE_RUNNING)
        panic("phase6: main task state changed");
    if (!task_check_canary(&task_boot) ||
        !task_check_canary(ctx->consumer) ||
        !task_check_canary(ctx->worker1) ||
        !task_check_canary(ctx->worker2) ||
        !task_check_canary(ctx->main_task))
        panic("phase6: stack canary corrupted");
    if (lapic_timer_masked())
        panic("phase6: LAPIC timer became masked");

    console_printf("block: waits=%u consumed=%u mutex=%u mutex_done=%u "
                   "ticks=%u trap_sched=%u\n",
                   ctx->produced, ctx->consumed, ctx->mutex_counter,
                   ctx->mutex_done, read_ticks(), cpu->trap_sched_count);
    console_write("TEST PASS: wait-queue\n");
    console_write("TEST PASS: wait-timeout\n");
    console_write("TEST PASS: sleep-tick\n");
    console_write("TEST PASS: wake-before-block\n");
    console_write("TEST PASS: lost-wakeup\n");
    console_write("TEST PASS: mutex\n");
    console_write("TEST PASS: phase6\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_phase6(void)
{
    struct task *consumer;
    struct task *main_task;
    struct task *worker1;
    struct task *worker2;

    if (CONFIG_SMP_CPUS != 1U)
        panic("wait selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("wait selftest requires a quiescent setup");

    task_init_boot();
    sched_init(&task_boot);
    timer_start();

    if (lapic_timer_masked())
        panic("wait selftest: timer is masked after start");
    if (arch_irq_enabled())
        panic("wait selftest: timer start enabled interrupts");

    wait_queue_init(&wait_ctx.timeout_wq);
    wait_queue_init(&wait_ctx.item_wq);
    wait_queue_init(&wait_ctx.wait_done_wq);
    wait_queue_init(&wait_ctx.mutex_done_wq);
    wait_queue_init(&wait_ctx.park_wq);
    wait_queue_init(&wait_ctx.race_wq);
    mutex_init(&wait_ctx.test_mutex);

    wait_ctx.produced = 0U;
    wait_ctx.consumed = 0U;
    wait_ctx.wait_done = 0U;
    wait_ctx.mutex_done = 0U;
    wait_ctx.mutex_counter = 0U;
    wait_ctx.consumer = NULL;
    wait_ctx.worker1 = NULL;
    wait_ctx.worker2 = NULL;
    wait_ctx.main_task = NULL;

    consumer = task_create(wait_consumer_entry, &wait_ctx, "wait-consumer");
    main_task = task_create(wait_main_entry, &wait_ctx, "wait-main");
    worker1 = task_create(mutex_worker_entry, &wait_ctx, "mutex-w1");
    worker2 = task_create(mutex_worker_entry, &wait_ctx, "mutex-w2");
    if (consumer == NULL || main_task == NULL ||
        worker1 == NULL || worker2 == NULL)
        panic("wait selftest: task pool exhausted");

    wait_ctx.consumer = consumer;
    wait_ctx.main_task = main_task;
    wait_ctx.worker1 = worker1;
    wait_ctx.worker2 = worker2;

    /*
     * Consumer runs first and blocks on item_wq.  The main task then runs
     * the timeout tests before producing items; mutex workers start only
     * when the main task enqueues them for the final subtest.
     */
    sched_enqueue(consumer);
    sched_enqueue(main_task);

    sched_schedule();

    /*
     * Phase 6 intentionally lets every test task sleep (the timeout tests
     * have no other runnable task), so the boot/idle task can become current
     * again.  Do not treat that as failure: enter the normal idle loop so a
     * timer tick can wake and schedule the main task again.
     */
    cpu_idle_loop();
}
