#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "kt/completion.h"
#include "kt/kernel_cpu.h"
#include "kt/list.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

/*
 * kt_completion 语义测试。
 *
 * 覆盖：
 *   - complete() 先于 wait()：计数可累积，try_wait() 消费；
 *   - 一个 waiter：complete() 只唤醒一个，第二个 waiter 保持阻塞；
 *   - complete_all()：全部 waiter 唤醒，后续 wait() 立即返回；
 *   - wait_timeout()：无完成时超时返回 false；
 *   - 多个等待者跨 CPU 被唤醒。
 *
 * IRQ 上下文中的 complete()/complete_all() 由实现在 IRQ 安全路径下承担；
 * 这里通过 task 上下文和跨 CPU 唤醒覆盖其调度/唤醒部分。
 */
#define COMPLETION_WAITERS 5U
#define COMPLETION_TIMEOUT_TICKS 200U

struct completion_test_ctx;

struct completion_waiter_arg {
    struct completion_test_ctx *ctx;
    kt_completion_t *completion;
    uint32_t cpu;
    uint32_t index;
    bool timed;
    uint32_t timeout_ticks;
    volatile uint32_t woke;
    volatile uint32_t timed_out;
};

struct completion_test_ctx {
    kt_completion_t before_wait;
    kt_completion_t one_by_one;
    kt_completion_t all;
    kt_completion_t timeout;

    kt_wait_queue_t ready_wq;
    kt_wait_queue_t event_wq;
    kt_wait_queue_t park_wq;

    volatile uint32_t ready;
    volatile uint32_t timed_out;

    struct kt_task *controller;
    struct kt_task *waiters[COMPLETION_WAITERS];
    struct completion_waiter_arg args[COMPLETION_WAITERS];
};

static struct completion_test_ctx completion_ctx;

static bool ready_ready(void *arg)
{
    struct completion_test_ctx *ctx = arg;

    return ctx->ready == COMPLETION_WAITERS;
}

static void mark_ready(void *arg)
{
    struct completion_test_ctx *ctx = arg;

    ctx->ready++;
}

static bool one_woken(void *arg)
{
    struct completion_test_ctx *ctx = arg;

    return ctx->args[0].woke + ctx->args[1].woke == 1U;
}

static bool both_woken(void *arg)
{
    struct completion_test_ctx *ctx = arg;

    return ctx->args[0].woke + ctx->args[1].woke == 2U;
}

static bool all_woken(void *arg)
{
    struct completion_test_ctx *ctx = arg;

    return ctx->args[2].woke + ctx->args[3].woke == 2U;
}

static bool timeout_finished(void *arg)
{
    struct completion_test_ctx *ctx = arg;

    return ctx->timed_out != 0U;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void park_forever(struct completion_test_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("completion: park condition became true");
    panic("completion: parked task returned");
}

static bool task_is_blocked(struct kt_task *task)
{
    uint32_t cpu = task->cpu.affinity;
    uint64_t flags;
    bool blocked;

    if (cpu >= KT_CONFIG_SMP_CPUS)
        panic("completion: task %u has invalid affinity %u", task->id, cpu);
    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[cpu].rq_lock);
    blocked = task->state == KT_TASK_STATE_BLOCKED && !task->cpu.on_cpu;
    kt_spin_unlock(&kt_cpus[cpu].rq_lock);
    arch_irq_restore(flags);
    return blocked;
}

static void wait_all_waiters_blocked(struct completion_test_ctx *ctx)
{
    for (;;) {
        bool all = true;

        for (uint32_t i = 0U; i < COMPLETION_WAITERS; i++) {
            if (!task_is_blocked(ctx->waiters[i])) {
                all = false;
                break;
            }
        }
        if (all)
            return;
        kt_task_sleep_ticks(1U);
    }
}

static bool completion_test_self_check(kt_completion_t *c)
{
    return kt_completion_done(c);
}

static void completion_waiter_entry(void *arg)
{
    struct completion_waiter_arg *waiter = arg;
    struct completion_test_ctx *ctx = waiter->ctx;
    bool ok;

    if (this_cpu()->cpu_index != waiter->cpu)
        panic("completion: waiter %u started on wrong cpu", waiter->index);

    kt_wait_queue_signal_all(&ctx->ready_wq, mark_ready, ctx);

    if (waiter->timed) {
        ok = kt_completion_wait_timeout(waiter->completion,
                                        waiter->timeout_ticks);
        if (!ok) {
            waiter->timed_out = 1U;
            ctx->timed_out = 1U;
        }
    } else {
        kt_completion_wait(waiter->completion);
        ok = true;
    }

    if (ok)
        waiter->woke = 1U;
    kt_wait_queue_signal_all(&ctx->event_wq, NULL, NULL);
    park_forever(ctx);
}

static void completion_controller_entry(void *arg)
{
    struct completion_test_ctx *ctx = arg;
    uint32_t first;

    if (this_cpu()->cpu_index != 0U)
        panic("completion: controller is not on cpu 0");

    /* complete 先于 wait：count 可以累积，try_wait/wait_timeout 可以消费。 */
    kt_completion_init(&ctx->before_wait);
    if (completion_test_self_check(&ctx->before_wait))
        panic("completion: fresh completion done");
    if (kt_completion_try_wait(&ctx->before_wait))
        panic("completion: fresh try_wait succeeded");

    kt_completion_complete(&ctx->before_wait);
    kt_completion_complete(&ctx->before_wait);
    if (!kt_completion_wait_timeout(&ctx->before_wait, 10U))
        panic("completion: wait_timeout missed completed count");
    if (!kt_completion_try_wait(&ctx->before_wait))
        panic("completion: try_wait missed second count");
    if (kt_completion_try_wait(&ctx->before_wait))
        panic("completion: try_wait consumed a third count");
    if (completion_test_self_check(&ctx->before_wait))
        panic("completion: done after consuming counts");
    console_write("TEST PASS: completion-before-wait\n");

    /* complete_all 之后，新的等待立即返回，且 done 为真。 */
    kt_completion_complete_all(&ctx->before_wait);
    if (!completion_test_self_check(&ctx->before_wait))
        panic("completion: done after complete_all");
    kt_completion_wait(&ctx->before_wait);
    if (!kt_completion_try_wait(&ctx->before_wait))
        panic("completion: complete_all did not persist for try_wait");
    kt_completion_init(&ctx->before_wait);
    if (completion_test_self_check(&ctx->before_wait))
        panic("completion: done after reinit");
    console_write("TEST PASS: completion-complete-all\n");

    if (!kt_wait_queue_wait(&ctx->ready_wq, ready_ready, ctx, 0U))
        panic("completion: ready wait timed out");

    wait_all_waiters_blocked(ctx);

    /* 一个 complete 只唤醒两个等待者中的一个。 */
    kt_completion_complete(&ctx->one_by_one);
    if (!kt_wait_queue_wait(&ctx->event_wq, one_woken, ctx, 500U))
        panic("completion: first waiter did not wake");
    first = ctx->args[0].woke != 0U ? 0U : 1U;
    if (ctx->args[first].woke == 0U)
        panic("completion: no waiter woke");
    if (!task_is_blocked(ctx->waiters[first ^ 1U]))
        panic("completion: second waiter woke on first complete");

    kt_completion_complete(&ctx->one_by_one);
    if (!kt_wait_queue_wait(&ctx->event_wq, both_woken, ctx, 500U))
        panic("completion: second waiter did not wake");
    if (kt_completion_done(&ctx->one_by_one))
        panic("completion: done after consumed one-by-one completions");
    console_write("TEST PASS: completion-one-waiter\n");

    /* 两个等待者同时被 complete_all 唤醒。 */
    kt_completion_complete_all(&ctx->all);
    if (!kt_wait_queue_wait(&ctx->event_wq, all_woken, ctx, 500U))
        panic("completion: complete_all did not wake all waiters");
    if (!kt_completion_done(&ctx->all))
        panic("completion: complete_all left done false");
    kt_completion_wait(&ctx->all);
    if (!kt_completion_try_wait(&ctx->all))
        panic("completion: complete_all did not persist");
    console_write("TEST PASS: completion-all\n");

    /* 唯一一个带超时的 waiter 必须因超时返回 false。 */
    if (!kt_wait_queue_wait(&ctx->event_wq, timeout_finished, ctx, 0U))
        panic("completion: timeout waiter did not return");
    if (ctx->args[4].timed_out == 0U || ctx->args[4].woke != 0U)
        panic("completion: timeout waiter result is wrong");
    if (kt_completion_done(&ctx->timeout) || kt_completion_try_wait(&ctx->timeout))
        panic("completion: timeout waiter left completion done");
    console_write("TEST PASS: completion-timeout\n");

    for (uint32_t i = 0U; i < COMPLETION_WAITERS; i++) {
        if (!kt_task_check_canary(ctx->waiters[i]))
            panic("completion: waiter %u canary corrupted", i);
    }
    if (!kt_task_check_canary(ctx->controller))
        panic("completion: controller canary corrupted");
    console_write("TEST PASS: completion\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_completion(void)
{
    if (KT_CONFIG_SMP_CPUS < 4U)
        panic("completion selftest requires SMP>=4");
    if (arch_irq_enabled())
        panic("completion selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_cpus[i].online || kt_cpus[i].idle_task == NULL)
            panic("completion: cpu %u scheduler is not ready", i);
    }

    kt_wait_queue_init(&completion_ctx.ready_wq);
    kt_wait_queue_init(&completion_ctx.event_wq);
    kt_wait_queue_init(&completion_ctx.park_wq);
    kt_completion_init(&completion_ctx.one_by_one);
    kt_completion_init(&completion_ctx.all);
    kt_completion_init(&completion_ctx.timeout);
    completion_ctx.ready = 0U;
    completion_ctx.timed_out = 0U;

    completion_ctx.controller = kt_task_create_on(
        0U, completion_controller_entry, &completion_ctx, "compl-main");
    if (completion_ctx.controller == NULL)
        panic("completion: controller task creation failed");

    for (uint32_t i = 0U; i < COMPLETION_WAITERS; i++) {
        struct completion_waiter_arg *waiter = &completion_ctx.args[i];

        waiter->ctx = &completion_ctx;
        waiter->cpu = (i + 1U) % 4U;
        if (waiter->cpu == 0U)
            waiter->cpu = 1U;
        waiter->index = i;
        waiter->woke = 0U;
        waiter->timed_out = 0U;
        if (i < 2U) {
            waiter->completion = &completion_ctx.one_by_one;
            waiter->timed = false;
            waiter->timeout_ticks = 0U;
        } else if (i < 4U) {
            waiter->completion = &completion_ctx.all;
            waiter->timed = false;
            waiter->timeout_ticks = 0U;
        } else {
            waiter->completion = &completion_ctx.timeout;
            waiter->timed = true;
            waiter->timeout_ticks = COMPLETION_TIMEOUT_TICKS;
        }
        completion_ctx.waiters[i] = kt_task_create_on(
            waiter->cpu, completion_waiter_entry, waiter, "compl-wait");
        if (completion_ctx.waiters[i] == NULL)
            panic("completion: waiter %u task creation failed", i);
    }

    kt_sched_enqueue(completion_ctx.controller);
    for (uint32_t i = 0U; i < COMPLETION_WAITERS; i++)
        kt_sched_enqueue(completion_ctx.waiters[i]);

    kt_sched_schedule();
    cpu_idle_loop();
}
