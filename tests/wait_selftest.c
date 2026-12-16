#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "kt/list.h"
#include "kt/mutex.h"
#include "panic.h"
#include "platform.h"
#include "kt/preempt.h"
#include "kt/sched.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

#define WAIT_TEST_ITERS      128U
#define MUTEX_TEST_ITERS     64U
#define WAIT_TIMEOUT_TICKS   8U
#define SLEEP_TEST_TICKS     8U

struct phase6_ctx {
    kt_wait_queue_t timeout_wq;
    kt_wait_queue_t item_wq;
    kt_wait_queue_t wait_done_wq;
    kt_wait_queue_t mutex_done_wq;
    kt_wait_queue_t park_wq;
    kt_wait_queue_t race_wq;
    kt_mutex_t test_mutex;

    volatile uint32_t produced;
    volatile uint32_t consumed;
    volatile uint32_t wait_done;
    volatile uint32_t mutex_done;
    volatile uint32_t mutex_counter;

    struct kt_task *consumer;
    struct kt_task *worker1;
    struct kt_task *worker2;
    struct kt_task *main_task;
};

static struct phase6_ctx wait_ctx;

static uint32_t read_ticks(void)
{
    return kt_timer_ticks_current();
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
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("phase6: park condition became true");
}

static void wait_consumer_entry(void *arg)
{
    struct phase6_ctx *ctx = arg;

    for (uint32_t i = 0; i < WAIT_TEST_ITERS; i++) {
        if (!kt_wait_queue_wait(&ctx->item_wq, item_ready, ctx, 0U))
            panic("phase6: item wait timed out");
        kt_wait_queue_update(&ctx->item_wq, consume_one, ctx);
    }

    kt_wait_queue_signal_all(&ctx->wait_done_wq, mark_wait_done, ctx);
    park_forever(ctx);
    panic("phase6: consumer returned from park");
}

static void mutex_worker_entry(void *arg)
{
    struct phase6_ctx *ctx = arg;

    for (uint32_t i = 0; i < MUTEX_TEST_ITERS; i++) {
        uint32_t value;

        kt_mutex_lock(&ctx->test_mutex);
        /*
         * 故意采用读—让出—写：如果没有互斥，另一个 worker 可能在本 worker
         * 被切出期间读到相同的值，导致最终计数丢失更新。
         */
        value = ctx->mutex_counter;
        kt_sched_yield();
        ctx->mutex_counter = value + 1U;
        kt_mutex_unlock(&ctx->test_mutex);
        kt_sched_yield();
    }

    kt_wait_queue_signal_all(&ctx->mutex_done_wq, mark_mutex_done, ctx);
    park_forever(ctx);
    panic("phase6: mutex worker returned from park");
}

/*
 * “在实际调度之前被唤醒”这一窗口的确定性版本：
 * 持有队列锁时准备好 state+wait_node，随后由独立的 signaler 移除等待者，
 * 并在任务仍处于 on_cpu 时将其唤醒。kt_task_block()/调度器必须处理
 * wake_pending，让任务直接返回而不睡眠，也不丢失这次唤醒。
 */
static void prepare_self_wake_race(struct phase6_ctx *ctx)
{
    struct kt_task *cur = kt_sched_current();
    uint64_t flags;

    kt_spin_lock_irqsave(&ctx->race_wq.lock, &flags);
    if (cur->state != KT_TASK_STATE_RUNNING || cur->wait.queue != NULL)
        panic("phase6: bad task state before race test");
    cur->state = KT_TASK_STATE_BLOCKED;
    cur->cpu.wake_pending = false;
    cur->wait.queue = &ctx->race_wq;
    cur->wait.timed = false;
    cur->wait.deadline_ticks = 0U;
    kt_list_insert_last(&ctx->race_wq.waiters, &cur->links.wait);
    kt_spin_unlock_irqrestore(&ctx->race_wq.lock, flags);

    /* signaler 路径：移除等待者，然后唤醒仍处于 on_cpu 的任务。 */
    kt_spin_lock_irqsave(&ctx->race_wq.lock, &flags);
    if (!kt_list_contains(&ctx->race_wq.waiters, &cur->links.wait))
        panic("phase6: race waiter missing");
    kt_list_delete(&ctx->race_wq.waiters, &cur->links.wait);
    cur->wait.queue = NULL;
    cur->wait.timed = false;
    cur->wait.deadline_ticks = 0U;
    kt_task_unblock(cur);
    kt_spin_unlock_irqrestore(&ctx->race_wq.lock, flags);

    if (!cur->cpu.wake_pending)
        panic("phase6: wake_pending was not recorded");
}

static void test_wake_before_block(struct phase6_ctx *ctx)
{
    struct kt_task *cur = kt_sched_current();

    /*
     * 第 1 轮：唤醒在 kt_task_block() 之前到达；它必须进入调度器，在那里
     * 处理 wake_pending，然后返回且不丢失这次唤醒。
     */
    prepare_self_wake_race(ctx);
    kt_task_block();
    if (cur->state != KT_TASK_STATE_RUNNING || cur->cpu.wake_pending)
        panic("phase6: wake-before-block was lost");
    if (!kt_list_is_empty(&ctx->race_wq.waiters))
        panic("phase6: race wait queue not empty");

    /*
     * 第 2 轮：在 kt_task_block() 之前模拟一个 trap 返回调度点。调度器对
     * BLOCKED+wake_pending 的处理路径必须重新入队/取消阻塞，而不是让
     * 已被唤醒的任务继续睡眠。
     */
    prepare_self_wake_race(ctx);
    kt_sched_schedule();
    if (cur->state != KT_TASK_STATE_RUNNING || cur->cpu.wake_pending)
        panic("phase6: scheduler lost wake_pending");
    if (!kt_list_is_empty(&ctx->race_wq.waiters))
        panic("phase6: race wait queue not empty after scheduler");
}

static void wait_main_entry(void *arg)
{
    struct phase6_ctx *ctx = arg;
    struct kt_cpu *cpu = this_cpu();
    uint32_t start;
    uint32_t elapsed;
    uint64_t flags;

    /* 1. 等待队列超时在条件为假时唤醒任务。 */
    start = read_ticks();
    if (kt_wait_queue_wait(&ctx->timeout_wq, never_ready, ctx,
                        WAIT_TIMEOUT_TICKS))
        panic("phase6: false condition returned true");
    elapsed = read_ticks() - start;
    if (elapsed < WAIT_TIMEOUT_TICKS)
        panic("phase6: wait timeout fired too early (%u < %u)", elapsed,
              WAIT_TIMEOUT_TICKS);
    if (!kt_list_is_empty(&ctx->timeout_wq.waiters))
        panic("phase6: timeout waiter was left on the queue");
    if (ctx->main_task->wait.queue != NULL || ctx->main_task->wait.timed ||
        ctx->main_task->wait.deadline_ticks != 0U)
        panic("phase6: main task timeout state leaked");

    /* 2. 不经过等待队列的纯 tick 睡眠。 */
    start = read_ticks();
    kt_task_sleep_ticks(SLEEP_TEST_TICKS);
    elapsed = read_ticks() - start;
    if (elapsed < SLEEP_TEST_TICKS)
        panic("phase6: sleep returned too early (%u < %u)", elapsed,
              SLEEP_TEST_TICKS);
    if (ctx->main_task->wait.timed || ctx->main_task->wait.deadline_ticks != 0U)
        panic("phase6: sleep deadline leaked");

    /* 3. “准备与调度之间被唤醒”的窗口。 */
    test_wake_before_block(ctx);

    /* 4. 生产者/消费者交替进行；每个 item 都必须唤醒等待者。 */
    for (uint32_t i = 0; i < WAIT_TEST_ITERS; i++) {
        kt_wait_queue_signal_all(&ctx->item_wq, produce_one, ctx);
        kt_sched_yield();
    }

    if (!kt_wait_queue_wait(&ctx->wait_done_wq, wait_done_ready, ctx, 0U))
        panic("phase6: wait-done condition timed out");
    if (ctx->produced != WAIT_TEST_ITERS || ctx->consumed != WAIT_TEST_ITERS)
        panic("phase6: lost wait item produced=%u consumed=%u", ctx->produced,
              ctx->consumed);
    if (ctx->wait_done != 1U)
        panic("phase6: consumer done marker missing");

    /* 5. 两个任务在 mutex 保护下反复累加共享计数器。 */
    flags = arch_irq_save();
    kt_sched_enqueue(ctx->worker1);
    kt_sched_enqueue(ctx->worker2);
    arch_irq_restore(flags);

    if (!kt_wait_queue_wait(&ctx->mutex_done_wq, mutex_done_ready, ctx, 0U))
        panic("phase6: mutex-done condition timed out");
    if (ctx->mutex_done != 2U)
        panic("phase6: mutex workers done=%u", ctx->mutex_done);
    if (ctx->mutex_counter != 2U * MUTEX_TEST_ITERS)
        panic("phase6: mutex counter=%u, expected %u", ctx->mutex_counter,
              2U * MUTEX_TEST_ITERS);
    if (ctx->test_mutex.owner != NULL ||
        !kt_list_is_empty(&ctx->test_mutex.waiters) ||
        ctx->test_mutex.lock.lock != 0U)
        panic("phase6: mutex left inconsistent");

    if (!arch_irq_enabled())
        panic("phase6: interrupts disabled at completion");
    if (!kt_preemptible())
        panic("phase6: main task is not preemptible");
    if (kt_sched_current() != ctx->main_task ||
        ctx->main_task->preempt_count != 0U ||
        ctx->main_task->state != KT_TASK_STATE_RUNNING)
        panic("phase6: main task state changed");
    if (!kt_task_check_canary(&kt_task_boot) ||
        !kt_task_check_canary(ctx->consumer) ||
        !kt_task_check_canary(ctx->worker1) ||
        !kt_task_check_canary(ctx->worker2) ||
        !kt_task_check_canary(ctx->main_task))
        panic("phase6: stack canary corrupted");
    if (lapic_timer_masked())
        panic("phase6: LAPIC timer became masked");

    console_printf("block: waits=%u consumed=%u mutex=%u mutex_done=%u "
                   "ticks=%u trap_sched=%u\n",
                   ctx->produced, ctx->consumed, ctx->mutex_counter,
                   ctx->mutex_done, read_ticks(), host_cpu_of(cpu)->trap_sched_count);
    console_write("TEST PASS: wait-queue\n");
    console_write("TEST PASS: wait-timeout\n");
    console_write("TEST PASS: sleep-tick\n");
    console_write("TEST PASS: wake-before-block\n");
    console_write("TEST PASS: lost-wakeup\n");
    console_write("TEST PASS: mutex\n");
    console_write("TEST PASS: phase6\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_phase6(void)
{
    struct kt_task *consumer;
    struct kt_task *main_task;
    struct kt_task *worker1;
    struct kt_task *worker2;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("wait selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("wait selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    if (lapic_timer_masked())
        panic("wait selftest: timer is masked after start");
    if (arch_irq_enabled())
        panic("wait selftest: timer start enabled interrupts");

    kt_wait_queue_init(&wait_ctx.timeout_wq);
    kt_wait_queue_init(&wait_ctx.item_wq);
    kt_wait_queue_init(&wait_ctx.wait_done_wq);
    kt_wait_queue_init(&wait_ctx.mutex_done_wq);
    kt_wait_queue_init(&wait_ctx.park_wq);
    kt_wait_queue_init(&wait_ctx.race_wq);
    kt_mutex_init(&wait_ctx.test_mutex);

    wait_ctx.produced = 0U;
    wait_ctx.consumed = 0U;
    wait_ctx.wait_done = 0U;
    wait_ctx.mutex_done = 0U;
    wait_ctx.mutex_counter = 0U;
    wait_ctx.consumer = NULL;
    wait_ctx.worker1 = NULL;
    wait_ctx.worker2 = NULL;
    wait_ctx.main_task = NULL;

    consumer = kt_task_create(wait_consumer_entry, &wait_ctx, "wait-consumer");
    main_task = kt_task_create(wait_main_entry, &wait_ctx, "wait-main");
    worker1 = kt_task_create(mutex_worker_entry, &wait_ctx, "mutex-w1");
    worker2 = kt_task_create(mutex_worker_entry, &wait_ctx, "mutex-w2");
    if (consumer == NULL || main_task == NULL ||
        worker1 == NULL || worker2 == NULL)
        panic("wait selftest: task pool exhausted");

    wait_ctx.consumer = consumer;
    wait_ctx.main_task = main_task;
    wait_ctx.worker1 = worker1;
    wait_ctx.worker2 = worker2;

    /*
     * consumer 先运行并阻塞在 item_wq 上。随后主任务先执行超时测试，
     * 再开始生产 item；mutex worker 只在主任务为最后一个子测试将它们
     * 入队时才启动。
     */
    kt_sched_enqueue(consumer);
    kt_sched_enqueue(main_task);

    kt_sched_schedule();

    /*
     * 阶段 6 有意让每个测试任务都睡眠（超时测试期间没有其他可运行任务），
     * 因此 boot/idle 任务可能再次成为 current。不要将其视为失败：进入
     * 正常的 idle 循环，让定时器 tick 重新唤醒并调度主任务。
     */
    cpu_idle_loop();
}
