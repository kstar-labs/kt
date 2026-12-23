#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "kt/completion.h"
#include "kt/kernel_cpu.h"
#include "kt/kernel_port.h"
#include "kt/list.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/sem.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "trap.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

/*
 * 在真实 trap_dispatch() 上下文（IF 关闭、irq_depth > 0）中验证：
 *   - completion 的 complete() 与 complete_all()；
 *   - semaphore 的 up()；
 *   - completion try_wait() 和 semaphore trydown() ；
 * 同时验证回调确实观察到 IRQ 上下文，且控制器在返回后不再处于 IRQ 上下文。
 *
 * 该测试使用参考宿主的软件中断测试向量 0x81；回调不得阻塞或调用调度器。
 */
#define SYNC_IRQ_WAITERS 4U
#define SYNC_IRQ_TIMEOUT 500U

struct sync_irq_ctx;

struct sync_irq_waiter_arg {
    struct sync_irq_ctx *ctx;
    uint32_t cpu;
    uint32_t index;
    enum {
        SYNC_IRQ_COMPLETION_ONE,
        SYNC_IRQ_COMPLETION_ALL,
        SYNC_IRQ_SEM,
    } kind;
};

struct sync_irq_ctx {
    kt_completion_t completion_one;
    kt_completion_t completion_all;
    kt_completion_t completion_try;
    kt_sem_t sem;
    kt_sem_t sem_try;

    kt_wait_queue_t ready_wq;
    kt_wait_queue_t event_wq;
    kt_wait_queue_t park_wq;

    volatile uint32_t ready;
    uint32_t completion_one_woke;
    uint32_t completion_all_woke;
    uint32_t sem_woke;
    volatile uint32_t try_completion_ok;
    volatile uint32_t try_sem_ok;
    volatile uint32_t try_done;
    volatile uint32_t action;
    volatile uint32_t callback_context_bad;
    uint32_t callback_count;

    struct kt_task *controller;
    struct kt_task *waiters[SYNC_IRQ_WAITERS];
    struct sync_irq_waiter_arg args[SYNC_IRQ_WAITERS];
};

static struct sync_irq_ctx sync_irq_ctx;

static bool ready_ready(void *arg)
{
    struct sync_irq_ctx *ctx = arg;

    return ctx->ready == SYNC_IRQ_WAITERS;
}

static void mark_ready(void *arg)
{
    struct sync_irq_ctx *ctx = arg;

    ctx->ready++;
}

static bool completion_one_woke(void *arg)
{
    struct sync_irq_ctx *ctx = arg;

    return kt_atomic_load_acquire_u32(&ctx->completion_one_woke) == 1U;
}

static bool completion_all_woke(void *arg)
{
    struct sync_irq_ctx *ctx = arg;

    return kt_atomic_load_acquire_u32(&ctx->completion_all_woke) == 2U;
}

static bool sem_woke(void *arg)
{
    struct sync_irq_ctx *ctx = arg;

    return kt_atomic_load_acquire_u32(&ctx->sem_woke) == 1U;
}

static bool try_done(void *arg)
{
    struct sync_irq_ctx *ctx = arg;

    return ctx->try_done != 0U;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void park_forever(struct sync_irq_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("sync-irq: park condition became true");
    panic("sync-irq: parked task returned");
}

static bool task_is_blocked(struct kt_task *task)
{
    uint32_t cpu = task->cpu.affinity;
    uint64_t flags;
    bool blocked;

    if (cpu >= KT_CONFIG_SMP_CPUS)
        panic("sync-irq: task %u has invalid affinity %u", task->id, cpu);
    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[cpu].rq_lock);
    blocked = task->state == KT_TASK_STATE_BLOCKED && !task->cpu.on_cpu;
    kt_spin_unlock(&kt_cpus[cpu].rq_lock);
    arch_irq_restore(flags);
    return blocked;
}

static void wait_all_blocked(struct sync_irq_ctx *ctx)
{
    for (;;) {
        bool all = true;

        for (uint32_t i = 0U; i < SYNC_IRQ_WAITERS; i++) {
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

static void sync_irq_waiter_entry(void *arg)
{
    struct sync_irq_waiter_arg *waiter = arg;
    struct sync_irq_ctx *ctx = waiter->ctx;

    if (this_cpu()->cpu_index != waiter->cpu)
        panic("sync-irq: waiter %u on wrong cpu", waiter->index);

    kt_wait_queue_signal_all(&ctx->ready_wq, mark_ready, ctx);

    switch (waiter->kind) {
    case SYNC_IRQ_COMPLETION_ONE:
        kt_completion_wait(&ctx->completion_one);
        kt_atomic_fetch_add_u32(&ctx->completion_one_woke, 1U);
        break;
    case SYNC_IRQ_COMPLETION_ALL:
        kt_completion_wait(&ctx->completion_all);
        kt_atomic_fetch_add_u32(&ctx->completion_all_woke, 1U);
        break;
    case SYNC_IRQ_SEM:
        kt_sem_down(&ctx->sem);
        kt_atomic_fetch_add_u32(&ctx->sem_woke, 1U);
        break;
    default:
        panic("sync-irq: invalid waiter kind");
    }

    kt_wait_queue_signal_all(&ctx->event_wq, NULL, NULL);
    park_forever(ctx);
}

static void sync_irq_callback(void *arg)
{
    struct sync_irq_ctx *ctx = arg;

    if (!kt_port_in_irq_context())
        ctx->callback_context_bad = 1U;
    kt_atomic_fetch_add_u32(&ctx->callback_count, 1U);

    switch (ctx->action) {
    case 0U:
        kt_completion_complete(&ctx->completion_one);
        break;
    case 1U:
        kt_completion_complete_all(&ctx->completion_all);
        break;
    case 2U:
        kt_sem_up(&ctx->sem);
        break;
    case 3U:
        if (kt_completion_try_wait(&ctx->completion_try))
            ctx->try_completion_ok = 1U;
        if (kt_sem_trydown(&ctx->sem_try))
            ctx->try_sem_ok = 1U;
        ctx->try_done = 1U;
        break;
    default:
        panic("sync-irq: invalid callback action %u", ctx->action);
    }
}

static void sync_irq_controller_entry(void *arg)
{
    struct sync_irq_ctx *ctx = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("sync-irq: controller is not on cpu 0");
    if (kt_port_in_irq_context())
        panic("sync-irq: controller already in IRQ context");

    if (!kt_wait_queue_wait(&ctx->ready_wq, ready_ready, ctx, 0U))
        panic("sync-irq: ready wait timed out");
    wait_all_blocked(ctx);

    trap_test_irq_install(sync_irq_callback, ctx);

    ctx->action = 0U;
    trap_test_irq_trigger();
    if (kt_port_in_irq_context())
        panic("sync-irq: IRQ context leaked after action 0");
    if (!kt_wait_queue_wait(&ctx->event_wq, completion_one_woke, ctx,
                            SYNC_IRQ_TIMEOUT))
        panic("sync-irq: IRQ completion did not wake waiter");

    ctx->action = 1U;
    trap_test_irq_trigger();
    if (kt_port_in_irq_context())
        panic("sync-irq: IRQ context leaked after action 1");
    if (!kt_wait_queue_wait(&ctx->event_wq, completion_all_woke, ctx,
                            SYNC_IRQ_TIMEOUT))
        panic("sync-irq: IRQ complete_all did not wake both waiters");

    ctx->action = 2U;
    trap_test_irq_trigger();
    if (kt_port_in_irq_context())
        panic("sync-irq: IRQ context leaked after action 2");
    if (!kt_wait_queue_wait(&ctx->event_wq, sem_woke, ctx,
                            SYNC_IRQ_TIMEOUT))
        panic("sync-irq: IRQ semaphore up did not wake waiter");

    ctx->action = 3U;
    trap_test_irq_trigger();
    if (kt_port_in_irq_context())
        panic("sync-irq: IRQ context leaked after action 3");
    if (!kt_wait_queue_wait(&ctx->event_wq, try_done, ctx,
                            SYNC_IRQ_TIMEOUT))
        panic("sync-irq: IRQ try operations did not run");
    if (ctx->try_completion_ok == 0U || ctx->try_sem_ok == 0U)
        panic("sync-irq: IRQ try operations failed");

    trap_test_irq_install(NULL, NULL);

    if (ctx->callback_context_bad != 0U)
        panic("sync-irq: callback did not observe IRQ context");
    if (ctx->callback_count != 4U)
        panic("sync-irq: callback count=%u", ctx->callback_count);
    if (kt_completion_done(&ctx->completion_one) ||
        kt_completion_try_wait(&ctx->completion_one))
        panic("sync-irq: completion_one count not consumed");
    if (!kt_completion_done(&ctx->completion_all))
        panic("sync-irq: completion_all not done");
    if (kt_sem_trydown(&ctx->sem) || kt_sem_trydown(&ctx->sem_try) ||
        kt_completion_try_wait(&ctx->completion_try))
        panic("sync-irq: try count not consumed");

    for (uint32_t i = 0U; i < SYNC_IRQ_WAITERS; i++) {
        if (!kt_task_check_canary(ctx->waiters[i]))
            panic("sync-irq: waiter %u canary corrupted", i);
    }
    if (!kt_task_check_canary(ctx->controller))
        panic("sync-irq: controller canary corrupted");
    console_write("TEST PASS: sync-irq-context\n");
    console_write("TEST PASS: sync-irq-completion\n");
    console_write("TEST PASS: sync-irq-complete-all\n");
    console_write("TEST PASS: sync-irq-sem-up\n");
    console_write("TEST PASS: sync-irq-try\n");
    console_write("TEST PASS: sync-irq\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_sync_irq(void)
{
    if (KT_CONFIG_SMP_CPUS < 4U)
        panic("sync-irq selftest requires SMP>=4");
    if (arch_irq_enabled())
        panic("sync-irq selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_cpus[i].online || kt_cpus[i].idle_task == NULL)
            panic("sync-irq: cpu %u scheduler is not ready", i);
    }

    kt_wait_queue_init(&sync_irq_ctx.ready_wq);
    kt_wait_queue_init(&sync_irq_ctx.event_wq);
    kt_wait_queue_init(&sync_irq_ctx.park_wq);
    kt_completion_init(&sync_irq_ctx.completion_one);
    kt_completion_init(&sync_irq_ctx.completion_all);
    kt_completion_init(&sync_irq_ctx.completion_try);
    kt_sem_init(&sync_irq_ctx.sem, 0U);
    kt_sem_init(&sync_irq_ctx.sem_try, 1U);
    kt_completion_complete(&sync_irq_ctx.completion_try);
    sync_irq_ctx.ready = 0U;
    sync_irq_ctx.completion_one_woke = 0U;
    sync_irq_ctx.completion_all_woke = 0U;
    sync_irq_ctx.sem_woke = 0U;
    sync_irq_ctx.try_completion_ok = 0U;
    sync_irq_ctx.try_sem_ok = 0U;
    sync_irq_ctx.try_done = 0U;
    sync_irq_ctx.action = 0U;
    sync_irq_ctx.callback_context_bad = 0U;
    sync_irq_ctx.callback_count = 0U;

    sync_irq_ctx.controller = kt_task_create_on(
        0U, sync_irq_controller_entry, &sync_irq_ctx, "irq-main");
    if (sync_irq_ctx.controller == NULL)
        panic("sync-irq: controller task creation failed");

    for (uint32_t i = 0U; i < SYNC_IRQ_WAITERS; i++) {
        struct sync_irq_waiter_arg *waiter = &sync_irq_ctx.args[i];

        waiter->ctx = &sync_irq_ctx;
        waiter->cpu = (i % 3U) + 1U;
        waiter->index = i;
        if (i == 0U)
            waiter->kind = SYNC_IRQ_COMPLETION_ONE;
        else if (i < 3U)
            waiter->kind = SYNC_IRQ_COMPLETION_ALL;
        else
            waiter->kind = SYNC_IRQ_SEM;
        sync_irq_ctx.waiters[i] = kt_task_create_on(
            waiter->cpu, sync_irq_waiter_entry, waiter, "irq-wait");
        if (sync_irq_ctx.waiters[i] == NULL)
            panic("sync-irq: waiter %u task creation failed", i);
    }

    kt_sched_enqueue(sync_irq_ctx.controller);
    for (uint32_t i = 0U; i < SYNC_IRQ_WAITERS; i++)
        kt_sched_enqueue(sync_irq_ctx.waiters[i]);

    kt_sched_schedule();
    cpu_idle_loop();
}
