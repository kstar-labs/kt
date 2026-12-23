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
 * timeout 与 signal 并发的计数不变量测试。
 *
 * 2 个 completion waiter 和 2 个 semaphore waiter 各自反复使用短 timeout；
 * 控制器同时交错调用 complete()/up()。结束时检查：
 *
 *   completion 成功次数 + 残留完成计数 == complete() 调用次数
 *   semaphore 成功次数 + 残留计数       == up() 调用次数
 *
 * 这样既允许 timeout 与 signal 先到者获胜，也能发现完成/信号丢失或重复消费。
 * 每个 waiter 最多执行 SYNCE1_ATTEMPTS 次，超时保证测试不会永久阻塞。
 */
#define SYNC_RACE_ATTEMPTS 50U
#define SYNC_RACE_SIGNALS  100U
#define SYNC_RACE_WAITERS  4U
#define SYNC_RACE_TIMEOUT  1000U

struct sync_race_ctx;

struct sync_race_waiter_arg {
    struct sync_race_ctx *ctx;
    uint32_t cpu;
    uint32_t index;
    bool semaphore;
};

struct sync_race_ctx {
    kt_completion_t completion;
    kt_sem_t sem;
    kt_wait_queue_t park_wq;
    uint32_t done;

    uint32_t completion_success;
    uint32_t sem_success;

    struct kt_task *controller;
    struct kt_task *waiters[SYNC_RACE_WAITERS];
    struct sync_race_waiter_arg args[SYNC_RACE_WAITERS];
};

static struct sync_race_ctx sync_race_ctx;

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void park_forever(struct sync_race_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("sync-race: park condition became true");
    panic("sync-race: parked task returned");
}

static void sync_race_waiter_entry(void *arg)
{
    struct sync_race_waiter_arg *waiter = arg;
    struct sync_race_ctx *ctx = waiter->ctx;

    if (this_cpu()->cpu_index != waiter->cpu)
        panic("sync-race: waiter %u on wrong cpu", waiter->index);

    for (uint32_t i = 0U; i < SYNC_RACE_ATTEMPTS; i++) {
        if (waiter->semaphore) {
            if (kt_sem_down_timeout(&ctx->sem, (i % 4U) + 1U))
                kt_atomic_fetch_add_u32(&ctx->sem_success, 1U);
        } else {
            if (kt_completion_wait_timeout(&ctx->completion,
                                           (i % 4U) + 1U))
                kt_atomic_fetch_add_u32(&ctx->completion_success, 1U);
        }
    }

    kt_atomic_fetch_add_u32(&ctx->done, 1U);
    kt_wait_queue_signal_all(&ctx->park_wq, NULL, NULL);
    park_forever(ctx);
}

static void sync_race_controller_entry(void *arg)
{
    struct sync_race_ctx *ctx = arg;
    uint32_t completion_left = 0U;
    uint32_t sem_left = 0U;
    uint32_t completion_success;
    uint32_t sem_success;

    if (this_cpu()->cpu_index != 0U)
        panic("sync-race: controller is not on cpu 0");

    for (uint32_t i = 0U; i < SYNC_RACE_SIGNALS; i++) {
        kt_completion_complete(&ctx->completion);
        kt_sem_up(&ctx->sem);
        if ((i % 4U) == 3U)
            kt_task_sleep_ticks(1U);
        else
            kt_sched_yield();
    }

    for (;;) {
        uint32_t done = kt_atomic_load_acquire_u32(&ctx->done);

        if (done == SYNC_RACE_WAITERS)
            break;
        if (done > SYNC_RACE_WAITERS)
            panic("sync-race: invalid done=%u", done);
        kt_task_sleep_ticks(1U);
    }

    while (kt_completion_try_wait(&ctx->completion))
        completion_left++;
    while (kt_sem_trydown(&ctx->sem))
        sem_left++;

    completion_success = kt_atomic_load_acquire_u32(&ctx->completion_success);
    sem_success = kt_atomic_load_acquire_u32(&ctx->sem_success);

    if (completion_success + completion_left != SYNC_RACE_SIGNALS)
        panic("sync-race: completion success=%u left=%u signals=%u",
              completion_success, completion_left, SYNC_RACE_SIGNALS);
    if (sem_success + sem_left != SYNC_RACE_SIGNALS)
        panic("sync-race: sem success=%u left=%u signals=%u",
              sem_success, sem_left, SYNC_RACE_SIGNALS);
    if (!kt_list_is_empty(&ctx->completion.waiters) ||
        !kt_list_is_empty(&ctx->sem.waiters))
        panic("sync-race: waiter list not empty");
    if (ctx->completion.lock.lock != 0U || ctx->sem.lock.lock != 0U)
        panic("sync-race: internal lock not released");
    if (kt_completion_try_wait(&ctx->completion) ||
        kt_sem_trydown(&ctx->sem))
        panic("sync-race: count survived drain");

    for (uint32_t i = 0U; i < SYNC_RACE_WAITERS; i++) {
        if (!kt_task_check_canary(ctx->waiters[i]))
            panic("sync-race: waiter %u canary corrupted", i);
    }
    if (!kt_task_check_canary(ctx->controller))
        panic("sync-race: controller canary corrupted");
    console_write("TEST PASS: sync-timeout-race-completion\n");
    console_write("TEST PASS: sync-timeout-race-sem\n");
    console_write("TEST PASS: sync-timeout-race\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_sync_timeout_race(void)
{
    if (KT_CONFIG_SMP_CPUS < 4U)
        panic("sync-timeout-race selftest requires SMP>=4");
    if (arch_irq_enabled())
        panic("sync-timeout-race selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_cpus[i].online || kt_cpus[i].idle_task == NULL)
            panic("sync-race: cpu %u scheduler is not ready", i);
    }

    kt_wait_queue_init(&sync_race_ctx.park_wq);
    kt_completion_init(&sync_race_ctx.completion);
    kt_sem_init(&sync_race_ctx.sem, 0U);
    sync_race_ctx.done = 0U;
    sync_race_ctx.completion_success = 0U;
    sync_race_ctx.sem_success = 0U;

    sync_race_ctx.controller = kt_task_create_on(
        0U, sync_race_controller_entry, &sync_race_ctx, "race-main");
    if (sync_race_ctx.controller == NULL)
        panic("sync-race: controller task creation failed");

    for (uint32_t i = 0U; i < SYNC_RACE_WAITERS; i++) {
        struct sync_race_waiter_arg *waiter = &sync_race_ctx.args[i];

        waiter->ctx = &sync_race_ctx;
        waiter->cpu = (i % 3U) + 1U;
        waiter->index = i;
        waiter->semaphore = i >= 2U;
        sync_race_ctx.waiters[i] = kt_task_create_on(
            waiter->cpu, sync_race_waiter_entry, waiter, "race-wait");
        if (sync_race_ctx.waiters[i] == NULL)
            panic("sync-race: waiter %u task creation failed", i);
    }

    kt_sched_enqueue(sync_race_ctx.controller);
    for (uint32_t i = 0U; i < SYNC_RACE_WAITERS; i++)
        kt_sched_enqueue(sync_race_ctx.waiters[i]);

    kt_sched_schedule();
    cpu_idle_loop();
}
