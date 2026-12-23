#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "kt/kernel_cpu.h"
#include "kt/list.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/sem.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

/*
 * kt_sem 语义测试。
 *
 * 覆盖：
 *   - 初始计数、trydown、down、up 的计数语义；
 *   - 两个 waiter 时 up 只唤醒一个；
 *   - up 唤醒后计数被消费；
 *   - wait_timeout 成功和超时路径；
 *   - 跨 CPU 唤醒。
 *
 * 计数以 count 为权威，不假设被唤醒的 waiter 必然获得计数；测试按这个语义
 * 检查，不要求 FIFO 顺序。
 */
#define SEM_WAITERS 4U
#define SEM_TIMEOUT_TICKS 500U
#define SEM_TIMED_WAKE_TICKS 2000U

struct sem_test_ctx;

struct sem_waiter_arg {
    struct sem_test_ctx *ctx;
    kt_sem_t *sem;
    uint32_t cpu;
    uint32_t index;
    bool timed;
    uint32_t timeout_ticks;
    volatile uint32_t woke;
    volatile uint32_t timed_out;
};

struct sem_test_ctx {
    kt_sem_t basic;
    kt_sem_t one_by_one;
    kt_sem_t timed_wake;
    kt_sem_t timeout;

    kt_wait_queue_t ready_wq;
    kt_wait_queue_t event_wq;
    kt_wait_queue_t park_wq;

    volatile uint32_t ready;

    struct kt_task *controller;
    struct kt_task *waiters[SEM_WAITERS];
    struct sem_waiter_arg args[SEM_WAITERS];
};

static struct sem_test_ctx sem_ctx;

static bool ready_ready(void *arg)
{
    struct sem_test_ctx *ctx = arg;

    return ctx->ready == SEM_WAITERS;
}

static void mark_ready(void *arg)
{
    struct sem_test_ctx *ctx = arg;

    ctx->ready++;
}

static bool one_woken(void *arg)
{
    struct sem_test_ctx *ctx = arg;

    return ctx->args[0].woke + ctx->args[1].woke == 1U;
}

static bool both_woken(void *arg)
{
    struct sem_test_ctx *ctx = arg;

    return ctx->args[0].woke + ctx->args[1].woke == 2U;
}

static bool timed_wake_woken(void *arg)
{
    struct sem_test_ctx *ctx = arg;

    return ctx->args[2].woke != 0U;
}

static bool timeout_finished(void *arg)
{
    struct sem_test_ctx *ctx = arg;

    return ctx->args[3].timed_out != 0U;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void park_forever(struct sem_test_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("sem: park condition became true");
    panic("sem: parked task returned");
}

static bool task_is_blocked(struct kt_task *task)
{
    uint32_t cpu = task->cpu.affinity;
    uint64_t flags;
    bool blocked;

    if (cpu >= KT_CONFIG_SMP_CPUS)
        panic("sem: task %u has invalid affinity %u", task->id, cpu);
    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[cpu].rq_lock);
    blocked = task->state == KT_TASK_STATE_BLOCKED && !task->cpu.on_cpu;
    kt_spin_unlock(&kt_cpus[cpu].rq_lock);
    arch_irq_restore(flags);
    return blocked;
}

static void wait_all_waiters_blocked(struct sem_test_ctx *ctx)
{
    for (;;) {
        bool all = true;

        for (uint32_t i = 0U; i < SEM_WAITERS; i++) {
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

static void sem_waiter_entry(void *arg)
{
    struct sem_waiter_arg *waiter = arg;
    struct sem_test_ctx *ctx = waiter->ctx;
    bool ok;

    if (this_cpu()->cpu_index != waiter->cpu)
        panic("sem: waiter %u started on wrong cpu", waiter->index);

    kt_wait_queue_signal_all(&ctx->ready_wq, mark_ready, ctx);

    if (waiter->timed) {
        ok = kt_sem_down_timeout(waiter->sem, waiter->timeout_ticks);
        if (!ok) {
            waiter->timed_out = 1U;
        }
    } else {
        kt_sem_down(waiter->sem);
        ok = true;
    }

    if (ok)
        waiter->woke = 1U;
    kt_wait_queue_signal_all(&ctx->event_wq, NULL, NULL);
    park_forever(ctx);
}

static void sem_controller_entry(void *arg)
{
    struct sem_test_ctx *ctx = arg;
    uint32_t first;

    if (this_cpu()->cpu_index != 0U)
        panic("sem: controller is not on cpu 0");

    /* 无等待者时的计数路径。 */
    kt_sem_init(&ctx->basic, 2U);
    if (!kt_sem_trydown(&ctx->basic) || !kt_sem_trydown(&ctx->basic) ||
        kt_sem_trydown(&ctx->basic))
        panic("sem: basic trydown count mismatch");
    kt_sem_up(&ctx->basic);
    if (!kt_sem_down_timeout(&ctx->basic, 10U))
        panic("sem: down_timeout missed available count");
    if (kt_sem_trydown(&ctx->basic))
        panic("sem: basic count was not consumed");
    kt_sem_up(&ctx->basic);
    kt_sem_down(&ctx->basic);
    if (kt_sem_trydown(&ctx->basic))
        panic("sem: down did not consume count");
    console_write("TEST PASS: semaphore-basic\n");

    if (!kt_wait_queue_wait(&ctx->ready_wq, ready_ready, ctx, 0U))
        panic("sem: ready wait timed out");

    wait_all_waiters_blocked(ctx);

    /* 两个 waiter：一次 up 只唤醒一个。 */
    kt_sem_up(&ctx->one_by_one);
    if (!kt_wait_queue_wait(&ctx->event_wq, one_woken, ctx, 500U))
        panic("sem: first waiter did not wake");
    first = ctx->args[0].woke != 0U ? 0U : 1U;
    if (ctx->args[first].woke == 0U)
        panic("sem: no waiter woke");
    if (!task_is_blocked(ctx->waiters[first ^ 1U]))
        panic("sem: second waiter woke on first up");

    kt_sem_up(&ctx->one_by_one);
    if (!kt_wait_queue_wait(&ctx->event_wq, both_woken, ctx, 500U))
        panic("sem: second waiter did not wake");
    if (kt_sem_trydown(&ctx->one_by_one))
        panic("sem: up count was not consumed by waiters");
    console_write("TEST PASS: semaphore-one\n");

    /* 带超时的 wait 被 up 唤醒，返回成功。 */
    kt_sem_up(&ctx->timed_wake);
    if (!kt_wait_queue_wait(&ctx->event_wq, timed_wake_woken, ctx, 0U))
        panic("sem: timed wake waiter did not return");
    if (ctx->args[2].timed_out != 0U || ctx->args[2].woke == 0U)
        panic("sem: timed wake result is wrong");
    if (kt_sem_trydown(&ctx->timed_wake))
        panic("sem: timed wake count was not consumed");
    console_write("TEST PASS: semaphore-timed-wake\n");

    /* 没有任何 up 时，wait_timeout 必须返回 false。 */
    if (!kt_wait_queue_wait(&ctx->event_wq, timeout_finished, ctx, 0U))
        panic("sem: timeout waiter did not return");
    if (ctx->args[3].timed_out == 0U || ctx->args[3].woke != 0U)
        panic("sem: timeout result is wrong");
    if (kt_sem_trydown(&ctx->timeout))
        panic("sem: timeout waiter left count available");
    console_write("TEST PASS: semaphore-timeout\n");

    for (uint32_t i = 0U; i < SEM_WAITERS; i++) {
        if (!kt_task_check_canary(ctx->waiters[i]))
            panic("sem: waiter %u canary corrupted", i);
    }
    if (!kt_task_check_canary(ctx->controller))
        panic("sem: controller canary corrupted");
    console_write("TEST PASS: semaphore\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_sem(void)
{
    if (KT_CONFIG_SMP_CPUS < 4U)
        panic("sem selftest requires SMP>=4");
    if (arch_irq_enabled())
        panic("sem selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_cpus[i].online || kt_cpus[i].idle_task == NULL)
            panic("sem: cpu %u scheduler is not ready", i);
    }

    kt_wait_queue_init(&sem_ctx.ready_wq);
    kt_wait_queue_init(&sem_ctx.event_wq);
    kt_wait_queue_init(&sem_ctx.park_wq);
    kt_sem_init(&sem_ctx.one_by_one, 0U);
    kt_sem_init(&sem_ctx.timed_wake, 0U);
    kt_sem_init(&sem_ctx.timeout, 0U);
    sem_ctx.ready = 0U;

    sem_ctx.controller = kt_task_create_on(
        0U, sem_controller_entry, &sem_ctx, "sem-main");
    if (sem_ctx.controller == NULL)
        panic("sem: controller task creation failed");

    for (uint32_t i = 0U; i < SEM_WAITERS; i++) {
        struct sem_waiter_arg *waiter = &sem_ctx.args[i];

        waiter->ctx = &sem_ctx;
        waiter->cpu = (i + 1U) % 4U;
        if (waiter->cpu == 0U)
            waiter->cpu = 1U;
        waiter->index = i;
        waiter->woke = 0U;
        waiter->timed_out = 0U;
        if (i < 2U) {
            waiter->sem = &sem_ctx.one_by_one;
            waiter->timed = false;
            waiter->timeout_ticks = 0U;
        } else if (i == 2U) {
            waiter->sem = &sem_ctx.timed_wake;
            waiter->timed = true;
            waiter->timeout_ticks = SEM_TIMED_WAKE_TICKS;
        } else {
            waiter->sem = &sem_ctx.timeout;
            waiter->timed = true;
            waiter->timeout_ticks = SEM_TIMEOUT_TICKS;
        }
        sem_ctx.waiters[i] = kt_task_create_on(
            waiter->cpu, sem_waiter_entry, waiter, "sem-wait");
        if (sem_ctx.waiters[i] == NULL)
            panic("sem: waiter %u task creation failed", i);
    }

    kt_sched_enqueue(sem_ctx.controller);
    for (uint32_t i = 0U; i < SEM_WAITERS; i++)
        kt_sched_enqueue(sem_ctx.waiters[i]);

    kt_sched_schedule();
    cpu_idle_loop();
}
