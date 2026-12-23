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
#include "kt/sem.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

/*
 * 阻塞在 completion/semaphore 上的 unpinned 任务在迁移后仍能正确处理
 * deadline 和唤醒。
 *
 * 四个定时等待者全部以 unpinned 方式创建并阻塞在两个 CPU 上；控制器在它们
 * 阻塞期间逐一调用 kt_task_set_affinity() 把他们绑定到其他 CPU。随后：
 *   - 一个 completion waiter 和一个 semaphore waiter 被完成/up 唤醒；
 *   - 另外两个只依赖 tick timeout 返回 false。
 *
 * 该测试覆盖 kt_task_set_affinity() 对 timed sleepq/deadline 的重基路径。
 */
#define SYNC_MIG_WAITERS 4U
#define SYNC_MIG_SIGNAL_TIMEOUT 2000U
#define SYNC_MIG_TIMEOUT_TICKS 1000U

struct sync_mig_ctx;

enum sync_mig_kind {
    SYNC_MIG_COMPLETION_SIGNAL = 0,
    SYNC_MIG_COMPLETION_TIMEOUT = 1,
    SYNC_MIG_SEM_SIGNAL = 2,
    SYNC_MIG_SEM_TIMEOUT = 3,
};

struct sync_mig_waiter_arg {
    struct sync_mig_ctx *ctx;
    uint32_t index;
    enum sync_mig_kind kind;
    uint32_t target_cpu;
    volatile uint32_t finished;
    volatile uint32_t result;
};

struct sync_mig_ctx {
    kt_completion_t completion_signal;
    kt_completion_t completion_timeout;
    kt_sem_t sem_signal;
    kt_sem_t sem_timeout;

    kt_wait_queue_t ready_wq;
    kt_wait_queue_t event_wq;
    kt_wait_queue_t park_wq;

    volatile uint32_t ready;
    volatile uint32_t completed_signal;
    volatile uint32_t timed_out;
    volatile uint32_t sem_signal_done;
    volatile uint32_t sem_timeout_done;

    struct kt_task *controller;
    struct kt_task *waiters[SYNC_MIG_WAITERS];
    struct sync_mig_waiter_arg args[SYNC_MIG_WAITERS];
};

static struct sync_mig_ctx sync_mig_ctx;

static bool ready_ready(void *arg)
{
    struct sync_mig_ctx *ctx = arg;

    return ctx->ready == SYNC_MIG_WAITERS;
}

static void mark_ready(void *arg)
{
    struct sync_mig_ctx *ctx = arg;

    ctx->ready++;
}

static bool signal_ready(void *arg)
{
    struct sync_mig_ctx *ctx = arg;

    return ctx->completed_signal != 0U && ctx->sem_signal_done != 0U;
}

static bool timeout_ready(void *arg)
{
    struct sync_mig_ctx *ctx = arg;

    return ctx->timed_out != 0U && ctx->sem_timeout_done != 0U;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void park_forever(struct sync_mig_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("sync-mig: park condition became true");
    panic("sync-mig: parked task returned");
}

static bool task_is_blocked(struct kt_task *task)
{
    uint32_t cpu = task->cpu.affinity;
    uint64_t flags;
    bool blocked;

    if (cpu >= KT_CONFIG_SMP_CPUS)
        panic("sync-mig: task %u has invalid affinity %u", task->id, cpu);
    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[cpu].rq_lock);
    blocked = task->state == KT_TASK_STATE_BLOCKED && !task->cpu.on_cpu;
    kt_spin_unlock(&kt_cpus[cpu].rq_lock);
    arch_irq_restore(flags);
    return blocked;
}

static void wait_all_blocked(struct sync_mig_ctx *ctx)
{
    for (;;) {
        bool all = true;

        for (uint32_t i = 0U; i < SYNC_MIG_WAITERS; i++) {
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

static void sync_mig_waiter_entry(void *arg)
{
    struct sync_mig_waiter_arg *waiter = arg;
    struct sync_mig_ctx *ctx = waiter->ctx;
    bool ok = false;

    kt_wait_queue_signal_all(&ctx->ready_wq, mark_ready, ctx);

    switch (waiter->kind) {
    case SYNC_MIG_COMPLETION_SIGNAL:
        ok = kt_completion_wait_timeout(&ctx->completion_signal,
                                        SYNC_MIG_SIGNAL_TIMEOUT);
        ctx->completed_signal = ok ? 1U : 0U;
        break;
    case SYNC_MIG_COMPLETION_TIMEOUT:
        ok = kt_completion_wait_timeout(&ctx->completion_timeout,
                                        SYNC_MIG_TIMEOUT_TICKS);
        ctx->timed_out = ok ? 0U : 1U;
        break;
    case SYNC_MIG_SEM_SIGNAL:
        ok = kt_sem_down_timeout(&ctx->sem_signal,
                                 SYNC_MIG_SIGNAL_TIMEOUT);
        ctx->sem_signal_done = ok ? 1U : 0U;
        break;
    case SYNC_MIG_SEM_TIMEOUT:
        ok = kt_sem_down_timeout(&ctx->sem_timeout,
                                 SYNC_MIG_TIMEOUT_TICKS);
        ctx->sem_timeout_done = ok ? 0U : 1U;
        break;
    default:
        panic("sync-mig: invalid waiter kind");
    }

    waiter->result = ok ? 1U : 0U;
    waiter->finished = 1U;
    kt_wait_queue_signal_all(&ctx->event_wq, NULL, NULL);
    park_forever(ctx);
}

static void sync_mig_controller_entry(void *arg)
{
    struct sync_mig_ctx *ctx = arg;
    uint32_t target_cpu[SYNC_MIG_WAITERS] = {1U, 2U, 3U, 1U};

    if (this_cpu()->cpu_index != 0U)
        panic("sync-mig: controller is not on cpu 0");

    if (!kt_wait_queue_wait(&ctx->ready_wq, ready_ready, ctx, 0U))
        panic("sync-mig: ready wait timed out");
    wait_all_blocked(ctx);

    for (uint32_t i = 0U; i < SYNC_MIG_WAITERS; i++) {
        if (!kt_task_set_affinity(ctx->waiters[i], target_cpu[i]))
            panic("sync-mig: affinity migration failed for waiter %u", i);
        if (ctx->waiters[i]->cpu.affinity != target_cpu[i])
            panic("sync-mig: waiter %u affinity=%u expected=%u", i,
                  ctx->waiters[i]->cpu.affinity, target_cpu[i]);
    }

    kt_completion_complete(&ctx->completion_signal);
    kt_sem_up(&ctx->sem_signal);

    if (!kt_wait_queue_wait(&ctx->event_wq, signal_ready, ctx,
                            SYNC_MIG_SIGNAL_TIMEOUT))
        panic("sync-mig: signalled waiters did not finish");
    if (!kt_wait_queue_wait(&ctx->event_wq, timeout_ready, ctx,
                            SYNC_MIG_SIGNAL_TIMEOUT))
        panic("sync-mig: timeout waiters did not finish");

    if (ctx->args[0].result == 0U || ctx->args[2].result == 0U)
        panic("sync-mig: signalled waiters returned false");
    if (ctx->args[1].result != 0U || ctx->args[3].result != 0U)
        panic("sync-mig: timeout waiters returned true");

    for (uint32_t i = 0U; i < SYNC_MIG_WAITERS; i++) {
        if (!kt_task_check_canary(ctx->waiters[i]))
            panic("sync-mig: waiter %u canary corrupted", i);
    }
    if (!kt_task_check_canary(ctx->controller))
        panic("sync-mig: controller canary corrupted");
    console_write("TEST PASS: sync-migration-timed\n");
    console_write("TEST PASS: sync-migration-timeout\n");
    console_write("TEST PASS: sync-migration\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_sync_migration(void)
{
    if (KT_CONFIG_SMP_CPUS < 4U)
        panic("sync-migration selftest requires SMP>=4");
    if (arch_irq_enabled())
        panic("sync-migration selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_cpus[i].online || kt_cpus[i].idle_task == NULL)
            panic("sync-mig: cpu %u scheduler is not ready", i);
    }

    kt_wait_queue_init(&sync_mig_ctx.ready_wq);
    kt_wait_queue_init(&sync_mig_ctx.event_wq);
    kt_wait_queue_init(&sync_mig_ctx.park_wq);
    kt_completion_init(&sync_mig_ctx.completion_signal);
    kt_completion_init(&sync_mig_ctx.completion_timeout);
    kt_sem_init(&sync_mig_ctx.sem_signal, 0U);
    kt_sem_init(&sync_mig_ctx.sem_timeout, 0U);
    sync_mig_ctx.ready = 0U;
    sync_mig_ctx.completed_signal = 0U;
    sync_mig_ctx.timed_out = 0U;
    sync_mig_ctx.sem_signal_done = 0U;
    sync_mig_ctx.sem_timeout_done = 0U;

    sync_mig_ctx.controller = kt_task_create_on(
        0U, sync_mig_controller_entry, &sync_mig_ctx, "mig-main");
    if (sync_mig_ctx.controller == NULL)
        panic("sync-mig: controller task creation failed");

    for (uint32_t i = 0U; i < SYNC_MIG_WAITERS; i++) {
        struct sync_mig_waiter_arg *waiter = &sync_mig_ctx.args[i];

        waiter->ctx = &sync_mig_ctx;
        waiter->index = i;
        waiter->kind = (enum sync_mig_kind)i;
        waiter->target_cpu = (i % 3U) + 1U;
        waiter->result = 0U;
        waiter->finished = 0U;
        sync_mig_ctx.waiters[i] = kt_task_create_unpinned(
            sync_mig_waiter_entry, waiter, "mig-wait");
        if (sync_mig_ctx.waiters[i] == NULL)
            panic("sync-mig: waiter %u task creation failed", i);
    }

    kt_sched_enqueue(sync_mig_ctx.controller);
    for (uint32_t i = 0U; i < SYNC_MIG_WAITERS; i++)
        kt_sched_enqueue(sync_mig_ctx.waiters[i]);

    kt_sched_schedule();
    cpu_idle_loop();
}
