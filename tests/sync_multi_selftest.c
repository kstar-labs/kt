#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "kt/completion.h"
#include "kt/kernel_cpu.h"
#include "kt/list.h"
#include "kt/sem.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

/*
 * completion / semaphore 的多等待者计数测试。
 *
 * completion：4 个等待者，两次 complete 后应恰好两个返回，剩余两个仍阻塞；
 * 再两次 complete 后全部返回。
 * semaphore：4 个等待者，两次 up 后应恰好两个返回；再两次 up 后全部返回。
 *
 * 这里只依赖 count/完成计数语义，不测试 FIFO 顺序。
 */
#define SYNC_MULTI_WAITERS 4U
#define SYNC_MULTI_TOTAL   (SYNC_MULTI_WAITERS * 2U)
#define SYNC_MULTI_TIMEOUT 500U

struct sync_multi_ctx;

struct sync_multi_waiter_arg {
    struct sync_multi_ctx *ctx;
    uint32_t cpu;
    uint32_t index;
    bool semaphore;
    volatile uint32_t woke;
};

struct sync_multi_ctx {
    kt_completion_t completion;
    kt_sem_t sem;

    kt_wait_queue_t ready_wq;
    kt_wait_queue_t event_wq;
    kt_wait_queue_t park_wq;

    volatile uint32_t ready;
    uint32_t completion_woke;
    uint32_t sem_woke;

    struct kt_task *controller;
    struct kt_task *waiters[SYNC_MULTI_TOTAL];
    struct sync_multi_waiter_arg args[SYNC_MULTI_TOTAL];
};

static struct sync_multi_ctx sync_multi_ctx;

static bool ready_ready(void *arg)
{
    struct sync_multi_ctx *ctx = arg;

    return ctx->ready == SYNC_MULTI_TOTAL;
}

static void mark_ready(void *arg)
{
    struct sync_multi_ctx *ctx = arg;

    ctx->ready++;
}

static bool completion_two(void *arg)
{
    struct sync_multi_ctx *ctx = arg;

    return kt_atomic_load_acquire_u32(&ctx->completion_woke) == 2U;
}

static bool completion_all(void *arg)
{
    struct sync_multi_ctx *ctx = arg;

    return kt_atomic_load_acquire_u32(&ctx->completion_woke) ==
           SYNC_MULTI_WAITERS;
}

static bool sem_two(void *arg)
{
    struct sync_multi_ctx *ctx = arg;

    return kt_atomic_load_acquire_u32(&ctx->sem_woke) == 2U;
}

static bool sem_all(void *arg)
{
    struct sync_multi_ctx *ctx = arg;

    return kt_atomic_load_acquire_u32(&ctx->sem_woke) ==
           SYNC_MULTI_WAITERS;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void park_forever(struct sync_multi_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("sync-multi: park condition became true");
    panic("sync-multi: parked task returned");
}

static bool task_is_blocked(struct kt_task *task)
{
    uint32_t cpu = task->cpu.affinity;
    uint64_t flags;
    bool blocked;

    if (cpu >= KT_CONFIG_SMP_CPUS)
        panic("sync-multi: task %u has invalid affinity %u", task->id, cpu);
    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[cpu].rq_lock);
    blocked = task->state == KT_TASK_STATE_BLOCKED && !task->cpu.on_cpu;
    kt_spin_unlock(&kt_cpus[cpu].rq_lock);
    arch_irq_restore(flags);
    return blocked;
}

static void wait_all_waiters_blocked(struct sync_multi_ctx *ctx)
{
    for (;;) {
        bool all = true;

        for (uint32_t i = 0U; i < SYNC_MULTI_TOTAL; i++) {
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

static void sync_multi_waiter_entry(void *arg)
{
    struct sync_multi_waiter_arg *waiter = arg;
    struct sync_multi_ctx *ctx = waiter->ctx;

    if (this_cpu()->cpu_index != waiter->cpu)
        panic("sync-multi: waiter %u on wrong cpu", waiter->index);

    kt_wait_queue_signal_all(&ctx->ready_wq, mark_ready, ctx);

    if (waiter->semaphore) {
        kt_sem_down(&ctx->sem);
        waiter->woke = 1U;
        kt_atomic_fetch_add_u32(&ctx->sem_woke, 1U);
    } else {
        kt_completion_wait(&ctx->completion);
        waiter->woke = 1U;
        kt_atomic_fetch_add_u32(&ctx->completion_woke, 1U);
    }

    kt_wait_queue_signal_all(&ctx->event_wq, NULL, NULL);
    park_forever(ctx);
}

static void check_remaining_blocked(struct sync_multi_ctx *ctx, bool semaphore,
                                    uint32_t expected_woke)
{
    uint32_t count = 0U;

    for (uint32_t i = 0U; i < SYNC_MULTI_TOTAL; i++) {
        if (ctx->args[i].semaphore != semaphore)
            continue;
        if (ctx->args[i].woke == 0U) {
            if (!task_is_blocked(ctx->waiters[i]))
                panic("sync-multi: remaining waiter %u is not blocked", i);
            count++;
        }
    }
    if (count != expected_woke)
        panic("sync-multi: remaining waiter count=%u expected=%u", count,
              expected_woke);
}

static void sync_multi_controller_entry(void *arg)
{
    struct sync_multi_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("sync-multi: controller is not on cpu 0");

    if (!kt_wait_queue_wait(&ctx->ready_wq, ready_ready, ctx, 0U))
        panic("sync-multi: ready wait timed out");
    wait_all_waiters_blocked(ctx);

    /* completion: two completions wake exactly two waiters. */
    kt_completion_complete(&ctx->completion);
    kt_completion_complete(&ctx->completion);
    if (!kt_wait_queue_wait(&ctx->event_wq, completion_two, ctx,
                            SYNC_MULTI_TIMEOUT))
        panic("sync-multi: completion did not wake two waiters");
    check_remaining_blocked(ctx, false, SYNC_MULTI_WAITERS - 2U);

    kt_completion_complete(&ctx->completion);
    kt_completion_complete(&ctx->completion);
    if (!kt_wait_queue_wait(&ctx->event_wq, completion_all, ctx,
                            SYNC_MULTI_TIMEOUT))
        panic("sync-multi: completion did not wake all waiters");
    if (kt_completion_done(&ctx->completion))
        panic("sync-multi: completion count was not consumed");
    console_write("TEST PASS: sync-multi-completion\n");

    /* semaphore: two ups wake exactly two waiters. */
    kt_sem_up(&ctx->sem);
    kt_sem_up(&ctx->sem);
    if (!kt_wait_queue_wait(&ctx->event_wq, sem_two, ctx,
                            SYNC_MULTI_TIMEOUT))
        panic("sync-multi: sem did not wake two waiters");
    check_remaining_blocked(ctx, true, SYNC_MULTI_WAITERS - 2U);

    kt_sem_up(&ctx->sem);
    kt_sem_up(&ctx->sem);
    if (!kt_wait_queue_wait(&ctx->event_wq, sem_all, ctx,
                            SYNC_MULTI_TIMEOUT))
        panic("sync-multi: sem did not wake all waiters");
    if (kt_sem_trydown(&ctx->sem))
        panic("sync-multi: sem count was not consumed");
    console_write("TEST PASS: sync-multi-sem\n");

    for (uint32_t i = 0U; i < SYNC_MULTI_TOTAL; i++) {
        if (!kt_task_check_canary(ctx->waiters[i]))
            panic("sync-multi: waiter %u canary corrupted", i);
    }
    if (!kt_task_check_canary(ctx->controller))
        panic("sync-multi: controller canary corrupted");
    console_write("TEST PASS: sync-multi\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_sync_multi(void)
{
    if (KT_CONFIG_SMP_CPUS < 4U)
        panic("sync-multi selftest requires SMP>=4");
    if (arch_irq_enabled())
        panic("sync-multi selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_cpus[i].online || kt_cpus[i].idle_task == NULL)
            panic("sync-multi: cpu %u scheduler is not ready", i);
    }

    kt_wait_queue_init(&sync_multi_ctx.ready_wq);
    kt_wait_queue_init(&sync_multi_ctx.event_wq);
    kt_wait_queue_init(&sync_multi_ctx.park_wq);
    kt_completion_init(&sync_multi_ctx.completion);
    kt_sem_init(&sync_multi_ctx.sem, 0U);
    sync_multi_ctx.ready = 0U;
    sync_multi_ctx.completion_woke = 0U;
    sync_multi_ctx.sem_woke = 0U;

    sync_multi_ctx.controller = kt_task_create_on(
        0U, sync_multi_controller_entry, &sync_multi_ctx, "multi-main");
    if (sync_multi_ctx.controller == NULL)
        panic("sync-multi: controller task creation failed");

    for (uint32_t i = 0U; i < SYNC_MULTI_TOTAL; i++) {
        struct sync_multi_waiter_arg *waiter = &sync_multi_ctx.args[i];

        waiter->ctx = &sync_multi_ctx;
        waiter->cpu = (i % 3U) + 1U;
        waiter->index = i;
        waiter->semaphore = i >= SYNC_MULTI_WAITERS;
        waiter->woke = 0U;
        sync_multi_ctx.waiters[i] = kt_task_create_on(
            waiter->cpu, sync_multi_waiter_entry, waiter, "multi-wait");
        if (sync_multi_ctx.waiters[i] == NULL)
            panic("sync-multi: waiter %u task creation failed", i);
    }

    kt_sched_enqueue(sync_multi_ctx.controller);
    for (uint32_t i = 0U; i < SYNC_MULTI_TOTAL; i++)
        kt_sched_enqueue(sync_multi_ctx.waiters[i]);

    kt_sched_schedule();
    cpu_idle_loop();
}
