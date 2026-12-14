#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "list.h"
#include "mutex.h"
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
 * Review coverage for wait-queue edge semantics:
 *   - signal_one / split update+wake_one wake exactly one waiter;
 *   - signal_all / split update+wake_all wake every waiter;
 *   - an empty queue still accepts a condition update;
 *   - several timed waiters expire in deadline order and clean their nodes;
 *   - three mutex waiters make progress with no lost counter updates.
 */
#define RW_GROUP 3U
#define RW_WAIT_TICKS 200U
#define RW_BLOCK_TICKS 8U
#define RW_MUTEX_ITERS 32U
#define RW_TIMEOUT_BASE 20U
#define RW_TIMEOUT_STEP 10U
#define RW_TIMEOUT_SLEEP 60U

struct rw_ctx;

struct rw_arg {
    struct rw_ctx *ctx;
    uint32_t index;
    uint32_t timeout_ticks;
};

struct rw_ctx {
    wait_queue_t target_wq;
    mutex_t mutex;
    struct task *controller;
    struct rw_arg args[RW_GROUP];
    uint32_t tokens;
    uint32_t order_seq;
    uint32_t order[RW_GROUP];
    uint32_t mutex_counter;
};

struct rw_counts {
    uint32_t ready;
    uint32_t blocked;
    uint32_t other;
};

static struct rw_ctx rw;

static bool rw_token_ready(void *arg)
{
    struct rw_ctx *ctx = arg;

    return ctx->tokens != 0U;
}

static void rw_add_token(void *arg)
{
    struct rw_ctx *ctx = arg;

    ctx->tokens++;
}

static void rw_set_three_tokens(void *arg)
{
    struct rw_ctx *ctx = arg;

    ctx->tokens = RW_GROUP;
}

static void rw_consume_token(void *arg)
{
    struct rw_ctx *ctx = arg;

    if (ctx->tokens == 0U)
        panic("review-wait: token underflow");
    ctx->tokens--;
}

static void rw_reset_tokens(void *arg)
{
    struct rw_ctx *ctx = arg;

    ctx->tokens = 0U;
}

static void rw_waiter_entry(void *arg)
{
    struct rw_arg *wa = arg;
    struct rw_ctx *ctx = wa->ctx;

    if (this_cpu()->cpu_index != 0U)
        panic("review-wait: waiter ran on cpu %u", this_cpu()->cpu_index);
    if (!wait_queue_wait(&ctx->target_wq, rw_token_ready, ctx, 0U))
        panic("review-wait: infinite waiter timed out");
    wait_queue_update(&ctx->target_wq, rw_consume_token, ctx);
    task_exit(0);
}

static void rw_timeout_entry(void *arg)
{
    struct rw_arg *wa = arg;
    struct rw_ctx *ctx = wa->ctx;
    uint32_t pos;

    if (this_cpu()->cpu_index != 0U)
        panic("review-wait: timeout worker ran on cpu %u",
              this_cpu()->cpu_index);
    if (wait_queue_wait(&ctx->target_wq, rw_token_ready, ctx,
                        wa->timeout_ticks))
        panic("review-wait: timeout worker saw a true condition");
    pos = atomic_fetch_add_u32(&ctx->order_seq, 1U);
    if (pos >= RW_GROUP)
        panic("review-wait: timeout order overflow %u", pos);
    ctx->order[pos] = wa->index;
    task_exit(0);
}

static void rw_mutex_entry(void *arg)
{
    struct rw_arg *wa = arg;
    struct rw_ctx *ctx = wa->ctx;

    if (this_cpu()->cpu_index != 0U)
        panic("review-wait: mutex worker ran on cpu %u",
              this_cpu()->cpu_index);
    for (uint32_t i = 0U; i < RW_MUTEX_ITERS; i++) {
        uint32_t value;

        mutex_lock(&ctx->mutex);
        value = ctx->mutex_counter;
        sched_yield();
        ctx->mutex_counter = value + 1U;
        mutex_unlock(&ctx->mutex);
        sched_yield();
    }
    task_exit(0);
}

static struct task *rw_spawn(struct rw_ctx *ctx, uint32_t index,
                             uint32_t timeout_ticks,
                             void (*entry)(void *), const char *name)
{
    struct task *task;

    if (index >= RW_GROUP)
        panic("review-wait: invalid worker index %u", index);
    ctx->args[index].ctx = ctx;
    ctx->args[index].index = index;
    ctx->args[index].timeout_ticks = timeout_ticks;
    task = task_create_on(0U, entry, &ctx->args[index], name);
    if (task == NULL)
        panic("review-wait: task pool exhausted");
    sched_enqueue(task);
    return task;
}

static bool rw_wait_all_blocked(struct rw_ctx *ctx, struct task **tasks,
                                uint32_t count, uint32_t timeout_ticks)
{
    uint32_t start = atomic_load_acquire_u32(&cpus[0].timer_ticks);

    for (;;) {
        uint64_t flags = arch_irq_save();
        bool all = true;
        uint32_t now;

        spin_lock(&cpus[0].rq_lock);
        for (uint32_t i = 0U; i < count; i++) {
            if (tasks[i] == NULL) {
                all = false;
                break;
            }
            if (tasks[i]->state != TASK_STATE_BLOCKED ||
                tasks[i]->cpu.on_cpu ||
                tasks[i]->wait.queue != &ctx->target_wq) {
                all = false;
                break;
            }
        }
        spin_unlock(&cpus[0].rq_lock);
        arch_irq_restore(flags);

        if (all)
            return true;
        now = atomic_load_acquire_u32(&cpus[0].timer_ticks);
        if (timer_tick_reached(now, start + timeout_ticks))
            return false;
        task_sleep_ticks(1U);
    }
}

static struct task *rw_state_counts(struct task **tasks, uint32_t count,
                                    struct rw_counts *out)
{
    struct task *ready = NULL;
    uint64_t flags;

    out->ready = 0U;
    out->blocked = 0U;
    out->other = 0U;

    flags = arch_irq_save();
    spin_lock(&cpus[0].rq_lock);
    for (uint32_t i = 0U; i < count; i++) {
        struct task *task = tasks[i];

        if (task == NULL)
            continue;
        if (task->state == TASK_STATE_READY && !task->cpu.on_cpu) {
            out->ready++;
            ready = task;
        } else if (task->state == TASK_STATE_BLOCKED &&
                   !task->cpu.on_cpu) {
            out->blocked++;
        } else {
            out->other++;
        }
    }
    spin_unlock(&cpus[0].rq_lock);
    arch_irq_restore(flags);
    return ready;
}

static void rw_reap(struct task **tasks, uint32_t count, struct task *task,
                    const char *what)
{
    int status = -1;

    if (!task_join(task, &status) || status != 0)
        panic("review-wait: %s join failed status=%d", what, status);
    for (uint32_t i = 0U; i < count; i++) {
        if (tasks[i] == task) {
            tasks[i] = NULL;
            return;
        }
    }
    panic("review-wait: %s was not in the active array", what);
}

static void rw_assert_empty(struct rw_ctx *ctx, const char *what)
{
    uint64_t flags;
    bool empty;

    spin_lock_irqsave(&ctx->target_wq.lock, &flags);
    empty = list_is_empty(&ctx->target_wq.waiters);
    spin_unlock_irqrestore(&ctx->target_wq.lock, flags);
    if (!empty)
        panic("review-wait: %s left waiters on the queue", what);
}

static void rw_single_wake_group(struct rw_ctx *ctx, bool split,
                                 const char *marker, const char *what)
{
    struct task *tasks[RW_GROUP] = { NULL, NULL, NULL };

    ctx->tokens = 0U;
    for (uint32_t i = 0U; i < RW_GROUP; i++)
        tasks[i] = rw_spawn(ctx, i, 0U, rw_waiter_entry, "rw-waiter");
    if (!rw_wait_all_blocked(ctx, tasks, RW_GROUP, RW_WAIT_TICKS))
        panic("review-wait: %s waiters never blocked", what);

    for (uint32_t remaining = RW_GROUP; remaining > 0U; remaining--) {
        struct rw_counts counts;
        struct task *ready;

        if (split) {
            wait_queue_update(&ctx->target_wq, rw_add_token, ctx);
            wait_queue_wake_one(&ctx->target_wq);
        } else {
            wait_queue_signal_one(&ctx->target_wq, rw_add_token, ctx);
        }

        ready = rw_state_counts(tasks, RW_GROUP, &counts);
        if (counts.ready != 1U || counts.blocked != remaining - 1U ||
            counts.other != 0U || ready == NULL)
            panic("review-wait: %s ready=%u blocked=%u other=%u "
                  "remaining=%u", what, counts.ready, counts.blocked,
                  counts.other, remaining);
        rw_reap(tasks, RW_GROUP, ready, what);
        if (ctx->tokens != 0U)
            panic("review-wait: %s token was not consumed", what);
    }

    rw_assert_empty(ctx, what);
    if (ctx->tokens != 0U)
        panic("review-wait: %s left token count %u", what, ctx->tokens);
    console_write(marker);
}

static void rw_all_wake_group(struct rw_ctx *ctx, bool split,
                              const char *marker, const char *what)
{
    struct task *tasks[RW_GROUP] = { NULL, NULL, NULL };
    struct rw_counts counts;
    struct task *ready;

    ctx->tokens = 0U;
    for (uint32_t i = 0U; i < RW_GROUP; i++)
        tasks[i] = rw_spawn(ctx, i, 0U, rw_waiter_entry, "rw-waiter");
    if (!rw_wait_all_blocked(ctx, tasks, RW_GROUP, RW_WAIT_TICKS))
        panic("review-wait: %s waiters never blocked", what);

    if (split) {
        wait_queue_update(&ctx->target_wq, rw_set_three_tokens, ctx);
        wait_queue_wake_all(&ctx->target_wq);
    } else {
        wait_queue_signal_all(&ctx->target_wq, rw_set_three_tokens, ctx);
    }

    ready = rw_state_counts(tasks, RW_GROUP, &counts);
    if (counts.ready != RW_GROUP || counts.blocked != 0U ||
        counts.other != 0U || ready == NULL)
        panic("review-wait: %s ready=%u blocked=%u other=%u", what,
              counts.ready, counts.blocked, counts.other);

    for (uint32_t i = 0U; i < RW_GROUP; i++) {
        if (tasks[i] != NULL)
            rw_reap(tasks, RW_GROUP, tasks[i], what);
    }

    rw_assert_empty(ctx, what);
    if (ctx->tokens != 0U)
        panic("review-wait: %s left token count %u", what, ctx->tokens);
    console_write(marker);
}

static void rw_one_waiter_group(struct rw_ctx *ctx, bool all,
                                 const char *marker, const char *what)
{
    struct task *tasks[RW_GROUP] = { NULL, NULL, NULL };
    struct rw_counts counts;
    struct task *ready;

    ctx->tokens = 0U;
    tasks[0] = rw_spawn(ctx, 0U, 0U, rw_waiter_entry, "rw-one-waiter");
    if (!rw_wait_all_blocked(ctx, tasks, 1U, RW_WAIT_TICKS))
        panic("review-wait: %s waiter never blocked", what);

    if (all)
        wait_queue_signal_all(&ctx->target_wq, rw_add_token, ctx);
    else
        wait_queue_signal_one(&ctx->target_wq, rw_add_token, ctx);
    ready = rw_state_counts(tasks, RW_GROUP, &counts);
    if (counts.ready != 1U || counts.blocked != 0U || counts.other != 0U ||
        ready == NULL)
        panic("review-wait: %s ready=%u blocked=%u other=%u", what,
              counts.ready, counts.blocked, counts.other);
    rw_reap(tasks, RW_GROUP, ready, what);
    rw_assert_empty(ctx, what);
    if (ctx->tokens != 0U)
        panic("review-wait: %s token count %u", what, ctx->tokens);
    console_write(marker);
}

static void rw_empty_signal_group(struct rw_ctx *ctx)
{
    rw_assert_empty(ctx, "empty signal");
    ctx->tokens = 0U;

    wait_queue_signal_one(&ctx->target_wq, rw_add_token, ctx);
    if (ctx->tokens != 1U)
        panic("review-wait: empty signal did not run the update");
    wait_queue_wake_one(&ctx->target_wq);
    if (ctx->tokens != 1U)
        panic("review-wait: empty wake changed the token");
    wait_queue_update(&ctx->target_wq, rw_reset_tokens, ctx);
    if (ctx->tokens != 0U)
        panic("review-wait: token reset failed");
    rw_assert_empty(ctx, "empty wake");
    console_write("TEST PASS: review-wait-empty-signal\n");
}

static void rw_timeout_group(struct rw_ctx *ctx)
{
    struct task *tasks[RW_GROUP] = { NULL, NULL, NULL };

    ctx->tokens = 0U;
    ctx->order_seq = 0U;
    for (uint32_t i = 0U; i < RW_GROUP; i++) {
        ctx->order[i] = 0xFFFFFFFFU;
        tasks[i] = rw_spawn(ctx, i,
                            RW_TIMEOUT_BASE + i * RW_TIMEOUT_STEP,
                            rw_timeout_entry, "rw-timeout");
    }
    if (!rw_wait_all_blocked(ctx, tasks, RW_GROUP, RW_BLOCK_TICKS))
        panic("review-wait: timeout workers never blocked");

    task_sleep_ticks(RW_TIMEOUT_SLEEP);
    for (uint32_t i = 0U; i < RW_GROUP; i++) {
        if (tasks[i] != NULL)
            rw_reap(tasks, RW_GROUP, tasks[i], "timeout");
    }

    if (ctx->order_seq != RW_GROUP)
        panic("review-wait: timeout order count=%u", ctx->order_seq);
    for (uint32_t i = 0U; i < RW_GROUP; i++) {
        if (ctx->order[i] != i)
            panic("review-wait: timeout order[%u]=%u", i,
                  ctx->order[i]);
    }
    rw_assert_empty(ctx, "timeout order");
    console_write("TEST PASS: review-wait-timeout-order\n");
}

static void rw_mutex_group(struct rw_ctx *ctx)
{
    struct task *tasks[RW_GROUP] = { NULL, NULL, NULL };

    ctx->mutex_counter = 0U;
    for (uint32_t i = 0U; i < RW_GROUP; i++)
        tasks[i] = rw_spawn(ctx, i, 0U, rw_mutex_entry, "rw-mutex");

    for (uint32_t i = 0U; i < RW_GROUP; i++) {
        if (tasks[i] != NULL)
            rw_reap(tasks, RW_GROUP, tasks[i], "mutex");
    }

    if (ctx->mutex_counter != RW_GROUP * RW_MUTEX_ITERS)
        panic("review-wait: mutex counter=%u expected=%u",
              ctx->mutex_counter, RW_GROUP * RW_MUTEX_ITERS);
    if (ctx->mutex.owner != NULL || !list_is_empty(&ctx->mutex.waiters) ||
        ctx->mutex.lock.lock != 0U)
        panic("review-wait: mutex left inconsistent");
    console_write("TEST PASS: review-mutex-three-waiters\n");
}

static void rw_controller_entry(void *arg)
{
    struct rw_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("review-wait: controller ran on cpu %u",
              this_cpu()->cpu_index);
    if (sched_current() != ctx->controller)
        panic("review-wait: controller pointer mismatch");
    if (ctx != &rw)
        panic("review-wait: context pointer mismatch");

    wait_queue_init(&ctx->target_wq);
    mutex_init(&ctx->mutex);
    ctx->tokens = 0U;
    ctx->order_seq = 0U;
    ctx->mutex_counter = 0U;

    rw_single_wake_group(ctx, false, "TEST PASS: review-wait-signal-one\n",
                         "signal-one");
    rw_single_wake_group(ctx, true, "TEST PASS: review-wait-split-update\n",
                         "split-update");
    rw_all_wake_group(ctx, false, "TEST PASS: review-wait-signal-all\n",
                      "signal-all");
    rw_all_wake_group(ctx, true, "TEST PASS: review-wait-wake-all\n",
                      "wake-all");
    rw_one_waiter_group(ctx, false,
                        "TEST PASS: review-wait-one-signal-one\n",
                        "one-signal-one");
    rw_one_waiter_group(ctx, true,
                        "TEST PASS: review-wait-one-signal-all\n",
                        "one-signal-all");
    rw_empty_signal_group(ctx);
    rw_timeout_group(ctx);
    rw_mutex_group(ctx);
    console_write("TEST PASS: review-wait\n");

    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_review_wait(void)
{
    struct task *controller;

    if (CONFIG_SMP_CPUS != 1U)
        panic("review-wait selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("review-wait selftest requires a quiescent setup");

    task_init_boot();
    sched_init(&task_boot);
    timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("review-wait: timer/IF setup is wrong");

    controller = task_create_rt_on(0U, TASK_SCHED_FIFO, SCHED_RT_PRIO_MAX,
                                   rw_controller_entry, &rw,
                                   "rw-controller");
    if (controller == NULL)
        panic("review-wait: task pool exhausted");
    rw.controller = controller;
    sched_enqueue(controller);

    sched_schedule();
    cpu_idle_loop();
}
