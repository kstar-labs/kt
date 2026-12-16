#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "kt/list.h"
#include "kt/mutex.h"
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
 * 等待队列边界语义的评审覆盖：
 *   - signal_one / 拆分的 update+wake_one 恰好唤醒一个等待者；
 *   - signal_all / 拆分的 update+wake_all 唤醒所有等待者；
 *   - 空队列仍接受条件更新；
 *   - 多个带超时的等待者按 deadline 顺序到期，并清理各自的节点；
 *   - 三个 mutex 等待者都能推进，且计数更新不丢失。
 */
#define RW_GROUP 3U
#define RW_WAIT_TICKS 200U
#define RW_BLOCK_TICKS 8U
#define RW_MUTEX_ITERS 32U
#define RW_TIMEOUT_BASE 20U
#define RW_TIMEOUT_STEP 10U
#define RW_TIMEOUT_SLEEP 60U
#define RW_STALE_TIMEOUT_TICKS 100U
#define RW_STALE_BUSY_TICKS 300U

struct rw_ctx;

struct rw_arg {
    struct rw_ctx *ctx;
    uint32_t index;
    uint32_t timeout_ticks;
};

struct rw_ctx {
    kt_wait_queue_t target_wq;
    kt_mutex_t mutex;
    struct kt_task *controller;
    struct rw_arg args[RW_GROUP];
    uint32_t tokens;
    uint32_t order_seq;
    uint32_t order[RW_GROUP];
    uint32_t mutex_counter;
    uint32_t stale_first_timed_out;
    uint32_t stale_second_woke;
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
    if (!kt_wait_queue_wait(&ctx->target_wq, rw_token_ready, ctx, 0U))
        panic("review-wait: infinite waiter timed out");
    kt_wait_queue_update(&ctx->target_wq, rw_consume_token, ctx);
    kt_task_exit(0);
}

static void rw_timeout_entry(void *arg)
{
    struct rw_arg *wa = arg;
    struct rw_ctx *ctx = wa->ctx;
    uint32_t pos;

    if (this_cpu()->cpu_index != 0U)
        panic("review-wait: timeout worker ran on cpu %u",
              this_cpu()->cpu_index);
    if (kt_wait_queue_wait(&ctx->target_wq, rw_token_ready, ctx,
                        wa->timeout_ticks))
        panic("review-wait: timeout worker saw a true condition");
    pos = kt_atomic_fetch_add_u32(&ctx->order_seq, 1U);
    if (pos >= RW_GROUP)
        panic("review-wait: timeout order overflow %u", pos);
    ctx->order[pos] = wa->index;
    kt_task_exit(0);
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

        kt_mutex_lock(&ctx->mutex);
        value = ctx->mutex_counter;
        kt_sched_yield();
        ctx->mutex_counter = value + 1U;
        kt_mutex_unlock(&ctx->mutex);
        kt_sched_yield();
    }
    kt_task_exit(0);
}

static struct kt_task *rw_spawn(struct rw_ctx *ctx, uint32_t index,
                             uint32_t timeout_ticks,
                             void (*entry)(void *), const char *name)
{
    struct kt_task *task;

    if (index >= RW_GROUP)
        panic("review-wait: invalid worker index %u", index);
    ctx->args[index].ctx = ctx;
    ctx->args[index].index = index;
    ctx->args[index].timeout_ticks = timeout_ticks;
    task = kt_task_create_on(0U, entry, &ctx->args[index], name);
    if (task == NULL)
        panic("review-wait: task pool exhausted");
    kt_sched_enqueue(task);
    return task;
}

static bool rw_wait_all_blocked(struct rw_ctx *ctx, struct kt_task **tasks,
                                uint32_t count, uint32_t timeout_ticks)
{
    uint32_t start = kt_timer_ticks_of(0);

    for (;;) {
        uint64_t flags = arch_irq_save();
        bool all = true;
        uint32_t now;

        kt_spin_lock(&kt_cpus[0].rq_lock);
        for (uint32_t i = 0U; i < count; i++) {
            if (tasks[i] == NULL) {
                all = false;
                break;
            }
            if (tasks[i]->state != KT_TASK_STATE_BLOCKED ||
                tasks[i]->cpu.on_cpu ||
                tasks[i]->wait.queue != &ctx->target_wq) {
                all = false;
                break;
            }
        }
        kt_spin_unlock(&kt_cpus[0].rq_lock);
        arch_irq_restore(flags);

        if (all)
            return true;
        now = kt_timer_ticks_of(0);
        if (kt_timer_tick_reached(now, start + timeout_ticks))
            return false;
        kt_task_sleep_ticks(1U);
    }
}

static struct kt_task *rw_state_counts(struct kt_task **tasks, uint32_t count,
                                    struct rw_counts *out)
{
    struct kt_task *ready = NULL;
    uint64_t flags;

    out->ready = 0U;
    out->blocked = 0U;
    out->other = 0U;

    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[0].rq_lock);
    for (uint32_t i = 0U; i < count; i++) {
        struct kt_task *task = tasks[i];

        if (task == NULL)
            continue;
        if (task->state == KT_TASK_STATE_READY && !task->cpu.on_cpu) {
            out->ready++;
            ready = task;
        } else if (task->state == KT_TASK_STATE_BLOCKED &&
                   !task->cpu.on_cpu) {
            out->blocked++;
        } else {
            out->other++;
        }
    }
    kt_spin_unlock(&kt_cpus[0].rq_lock);
    arch_irq_restore(flags);
    return ready;
}

static void rw_reap(struct kt_task **tasks, uint32_t count, struct kt_task *task,
                    const char *what)
{
    int status = -1;

    if (!kt_task_join(task, &status) || status != 0)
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

    kt_spin_lock_irqsave(&ctx->target_wq.lock, &flags);
    empty = kt_list_is_empty(&ctx->target_wq.waiters);
    kt_spin_unlock_irqrestore(&ctx->target_wq.lock, flags);
    if (!empty)
        panic("review-wait: %s left waiters on the queue", what);
}

static void rw_single_wake_group(struct rw_ctx *ctx, bool split,
                                 const char *marker, const char *what)
{
    struct kt_task *tasks[RW_GROUP] = { NULL, NULL, NULL };

    ctx->tokens = 0U;
    for (uint32_t i = 0U; i < RW_GROUP; i++)
        tasks[i] = rw_spawn(ctx, i, 0U, rw_waiter_entry, "rw-waiter");
    if (!rw_wait_all_blocked(ctx, tasks, RW_GROUP, RW_WAIT_TICKS))
        panic("review-wait: %s waiters never blocked", what);

    for (uint32_t remaining = RW_GROUP; remaining > 0U; remaining--) {
        struct rw_counts counts;
        struct kt_task *ready;

        if (split) {
            kt_wait_queue_update(&ctx->target_wq, rw_add_token, ctx);
            kt_wait_queue_wake_one(&ctx->target_wq);
        } else {
            kt_wait_queue_signal_one(&ctx->target_wq, rw_add_token, ctx);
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
    struct kt_task *tasks[RW_GROUP] = { NULL, NULL, NULL };
    struct rw_counts counts;
    struct kt_task *ready;

    ctx->tokens = 0U;
    for (uint32_t i = 0U; i < RW_GROUP; i++)
        tasks[i] = rw_spawn(ctx, i, 0U, rw_waiter_entry, "rw-waiter");
    if (!rw_wait_all_blocked(ctx, tasks, RW_GROUP, RW_WAIT_TICKS))
        panic("review-wait: %s waiters never blocked", what);

    if (split) {
        kt_wait_queue_update(&ctx->target_wq, rw_set_three_tokens, ctx);
        kt_wait_queue_wake_all(&ctx->target_wq);
    } else {
        kt_wait_queue_signal_all(&ctx->target_wq, rw_set_three_tokens, ctx);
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
    struct kt_task *tasks[RW_GROUP] = { NULL, NULL, NULL };
    struct rw_counts counts;
    struct kt_task *ready;

    ctx->tokens = 0U;
    tasks[0] = rw_spawn(ctx, 0U, 0U, rw_waiter_entry, "rw-one-waiter");
    if (!rw_wait_all_blocked(ctx, tasks, 1U, RW_WAIT_TICKS))
        panic("review-wait: %s waiter never blocked", what);

    if (all)
        kt_wait_queue_signal_all(&ctx->target_wq, rw_add_token, ctx);
    else
        kt_wait_queue_signal_one(&ctx->target_wq, rw_add_token, ctx);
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

    kt_wait_queue_signal_one(&ctx->target_wq, rw_add_token, ctx);
    if (ctx->tokens != 1U)
        panic("review-wait: empty signal did not run the update");
    kt_wait_queue_wake_one(&ctx->target_wq);
    if (ctx->tokens != 1U)
        panic("review-wait: empty wake changed the token");
    kt_wait_queue_update(&ctx->target_wq, rw_reset_tokens, ctx);
    if (ctx->tokens != 0U)
        panic("review-wait: token reset failed");
    rw_assert_empty(ctx, "empty wake");
    console_write("TEST PASS: review-wait-empty-signal\n");
}

static void rw_timeout_group(struct rw_ctx *ctx)
{
    struct kt_task *tasks[RW_GROUP] = { NULL, NULL, NULL };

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

    kt_task_sleep_ticks(RW_TIMEOUT_SLEEP);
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
    struct kt_task *tasks[RW_GROUP] = { NULL, NULL, NULL };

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
    if (ctx->mutex.owner != NULL || !kt_list_is_empty(&ctx->mutex.waiters) ||
        ctx->mutex.lock.lock != 0U)
        panic("review-wait: mutex left inconsistent");
    console_write("TEST PASS: review-mutex-three-waiters\n");
}

static bool rw_never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void rw_stale_first_entry(void *arg)
{
    struct rw_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("review-wait: stale first waiter ran on cpu %u",
              this_cpu()->cpu_index);
    if (kt_wait_queue_wait(&ctx->target_wq, rw_never_ready, ctx,
                        RW_STALE_TIMEOUT_TICKS))
        panic("review-wait: always-false waiter saw true condition");
    ctx->stale_first_timed_out = 1U;
    kt_task_exit(0);
}

static void rw_stale_second_entry(void *arg)
{
    struct rw_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("review-wait: stale second waiter ran on cpu %u",
              this_cpu()->cpu_index);
    if (!kt_wait_queue_wait(&ctx->target_wq, rw_token_ready, ctx, 0U))
        panic("review-wait: untimed stale waiter returned false");
    ctx->stale_second_woke = 1U;
    kt_task_exit(0);
}

static bool rw_task_is_ready_offcpu(struct kt_task *task)
{
    uint64_t flags = arch_irq_save();
    bool ready;

    kt_spin_lock(&kt_cpus[0].rq_lock);
    ready = task->state == KT_TASK_STATE_READY && !task->cpu.on_cpu &&
            !task->cpu.switching_out;
    kt_spin_unlock(&kt_cpus[0].rq_lock);
    arch_irq_restore(flags);
    return ready;
}

static void rw_wait_task_ready_busy(struct kt_task *task)
{
    uint32_t start = kt_timer_ticks_of(0);

    while (!rw_task_is_ready_offcpu(task)) {
        if (kt_timer_tick_reached(kt_timer_ticks_of(0),
                               start + RW_STALE_BUSY_TICKS))
            panic("review-wait: timed waiter %u never became READY",
                  task->id);
        arch_cpu_relax();
    }
}

static void rw_stale_timeout_group(struct rw_ctx *ctx)
{
    struct kt_task *tasks[2] = { NULL, NULL };
    struct rw_counts counts;
    uint64_t flags;
    kt_list_node_t *first;
    kt_list_node_t *second;

    rw_assert_empty(ctx, "stale-timeout start");
    ctx->tokens = 0U;
    ctx->stale_first_timed_out = 0U;
    ctx->stale_second_woke = 0U;

    tasks[0] = kt_task_create_on(0U, rw_stale_first_entry, ctx,
                              "rw-stale-first");
    if (tasks[0] == NULL)
        panic("review-wait: stale first task allocation failed");
    kt_sched_enqueue(tasks[0]);
    if (!rw_wait_all_blocked(ctx, tasks, 1U, RW_WAIT_TICKS))
        panic("review-wait: stale first waiter never blocked");

    tasks[1] = kt_task_create_on(0U, rw_stale_second_entry, ctx,
                              "rw-stale-second");
    if (tasks[1] == NULL)
        panic("review-wait: stale second task allocation failed");
    kt_sched_enqueue(tasks[1]);
    if (!rw_wait_all_blocked(ctx, tasks, 2U, RW_WAIT_TICKS))
        panic("review-wait: stale second waiter never blocked");

    /*
     * 让第一个等待者的 timeout 到期，同时保持 RT 控制器运行，使它只变为
     * READY、来不及清理自己的 wait 节点。
     */
    rw_wait_task_ready_busy(tasks[0]);

    flags = arch_irq_save();
    kt_spin_lock(&ctx->target_wq.lock);
    first = kt_list_first(&ctx->target_wq.waiters);
    second = first != NULL ? kt_list_node_next(first) : NULL;
    if (kt_list_count(&ctx->target_wq.waiters) != 2 ||
        kt_list_node_parent(first, struct kt_task, links.wait) != tasks[0] ||
        kt_list_node_parent(second, struct kt_task, links.wait) != tasks[1])
        panic("review-wait: stale waitqueue order wrong count=%d",
              kt_list_count(&ctx->target_wq.waiters));
    kt_spin_unlock(&ctx->target_wq.lock);
    arch_irq_restore(flags);

    rw_state_counts(tasks, 2U, &counts);
    if (counts.ready != 1U || counts.blocked != 1U ||
        counts.other != 0U)
        panic("review-wait: stale timeout state ready=%u blocked=%u other=%u",
              counts.ready, counts.blocked, counts.other);

    kt_wait_queue_signal_one(&ctx->target_wq, rw_add_token, ctx);
    rw_state_counts(tasks, 2U, &counts);
    if (counts.ready != 2U || counts.blocked != 0U ||
        counts.other != 0U)
        panic("review-wait: signal_one consumed by stale waiter "
              "ready=%u blocked=%u other=%u", counts.ready, counts.blocked,
              counts.other);

    rw_reap(tasks, 2U, tasks[1], "stale second");
    rw_reap(tasks, 2U, tasks[0], "stale first");
    if (ctx->stale_first_timed_out != 1U ||
        ctx->stale_second_woke != 1U)
        panic("review-wait: stale outcomes timeout=%u woke=%u",
              ctx->stale_first_timed_out, ctx->stale_second_woke);
    ctx->tokens = 0U;
    rw_assert_empty(ctx, "stale-timeout end");
    console_write("TEST PASS: review-wait-stale-timeout\n");
}

static void rw_controller_entry(void *arg)
{
    struct rw_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("review-wait: controller ran on cpu %u",
              this_cpu()->cpu_index);
    if (kt_sched_current() != ctx->controller)
        panic("review-wait: controller pointer mismatch");
    if (ctx != &rw)
        panic("review-wait: context pointer mismatch");

    kt_wait_queue_init(&ctx->target_wq);
    kt_mutex_init(&ctx->mutex);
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
    rw_stale_timeout_group(ctx);
    rw_mutex_group(ctx);
    console_write("TEST PASS: review-wait\n");

    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_review_wait(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("review-wait selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("review-wait selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("review-wait: timer/IF setup is wrong");

    controller = kt_task_create_rt_on(0U, KT_TASK_SCHED_FIFO, KT_SCHED_RT_PRIO_MAX,
                                   rw_controller_entry, &rw,
                                   "rw-controller");
    if (controller == NULL)
        panic("review-wait: task pool exhausted");
    rw.controller = controller;
    kt_sched_enqueue(controller);

    kt_sched_schedule();
    cpu_idle_loop();
}
