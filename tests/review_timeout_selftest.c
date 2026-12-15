#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "delay.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "sched.h"
#include "sched_prio.h"
#include "task.h"
#include "timer.h"
#include "waitqueue.h"
#include "types.h"

/*
 * 评审回归：一个带超时的 wait_queue 等待者在阻塞期间被迁移，随后在条件
 * 仍为假时被唤醒，它必须在新 CPU 的 tick 域中保留剩余超时。用例同时覆盖
 * 显式 task_set_affinity() 迁移，以及解除绑定后经唤醒放置发生的迁移。
 * BSP 故意晚于 AP 启动定时器，使两个 tick 计数器之间存在较大且确定的
 * 偏移。
 */
#define RTO_WORKER_CPU            1U
#define RTO_BSP_TIMER_DELAY_MS    500U
#define RTO_TIMEOUT_TICKS         200U
#define RTO_STATE_TIMEOUT_TICKS   300U

struct rto_ctx {
    wait_queue_t waitq;
    struct task *controller;
    struct task *worker;
    volatile uint32_t condition_calls;
    volatile uint32_t release;
    volatile uint32_t worker_done;
    volatile uint32_t worker_released;
    volatile uint32_t worker_cpu_after_wake;
};

static struct rto_ctx rto;

static bool rto_condition(void *arg)
{
    struct rto_ctx *ctx = arg;

    ctx->condition_calls++;
    return ctx->release != 0U;
}

static bool rto_blocked_offcpu(struct task *task, uint32_t cpu_index)
{
    uint64_t flags = arch_irq_save();
    bool blocked;

    spin_lock(&cpus[cpu_index].rq_lock);
    blocked = task->state == TASK_STATE_BLOCKED && !task->cpu.on_cpu &&
              !task->cpu.switching_out;
    spin_unlock(&cpus[cpu_index].rq_lock);
    arch_irq_restore(flags);
    return blocked;
}

static bool rto_wait_blocked(struct task *task, uint32_t cpu_index,
                             uint32_t timeout_ticks)
{
    uint32_t start = atomic_load_acquire_u32(&cpus[0].timer_ticks);

    while (!rto_blocked_offcpu(task, cpu_index)) {
        uint32_t now = atomic_load_acquire_u32(&cpus[0].timer_ticks);

        if (timer_tick_reached(now, start + timeout_ticks))
            return false;
        arch_cpu_relax();
    }
    return true;
}

static void rto_worker_entry(void *arg)
{
    struct rto_ctx *ctx = arg;
    bool released;

    if (this_cpu()->cpu_index != RTO_WORKER_CPU)
        panic("review-timeout: worker ran on cpu %u", this_cpu()->cpu_index);
    released = wait_queue_wait(&ctx->waitq, rto_condition, ctx,
                               RTO_TIMEOUT_TICKS);
    ctx->worker_cpu_after_wake = this_cpu()->cpu_index;
    ctx->worker_released = released ? 1U : 2U;
    ctx->worker_done = 1U;
    task_exit(0);
}

static void rto_reset_child_state(struct rto_ctx *ctx)
{
    ctx->condition_calls = 0U;
    ctx->release = 0U;
    ctx->worker_done = 0U;
    ctx->worker_released = 0U;
    ctx->worker_cpu_after_wake = 0xFFFFFFFFU;
    ctx->worker = NULL;
}

static struct task *rto_spawn_worker(struct rto_ctx *ctx)
{
    struct task *worker = task_create_on(RTO_WORKER_CPU, rto_worker_entry, ctx,
                                         "review-timeout-worker");

    if (worker == NULL)
        panic("review-timeout: task pool exhausted");
    ctx->worker = worker;
    sched_enqueue(worker);
    if (!rto_wait_blocked(worker, RTO_WORKER_CPU, RTO_STATE_TIMEOUT_TICKS))
        panic("review-timeout: worker did not block");
    if (!worker->wait.timed)
        panic("review-timeout: worker has no active timeout");
    return worker;
}

static void rto_let_worker_reblock(struct rto_ctx *ctx, struct task *worker)
{
    uint32_t start = atomic_load_acquire_u32(&cpus[0].timer_ticks);
    uint32_t now;

    for (;;) {
        if (ctx->worker_done)
            panic("review-timeout: worker exited early");
        if (rto_blocked_offcpu(worker, 0U) && ctx->condition_calls >= 2U)
            return;
        now = atomic_load_acquire_u32(&cpus[0].timer_ticks);
        if (timer_tick_reached(now, start + RTO_STATE_TIMEOUT_TICKS))
            panic("review-timeout: worker did not re-enter wait");
        task_sleep_ticks(1U);
    }
}

static void rto_check_deadline(struct task *worker)
{
    uint32_t deadline;
    uint32_t remaining;
    uint32_t tick_offset;
    uint32_t now0;
    uint32_t now1;
    uint64_t flags;

    flags = arch_irq_save();
    spin_lock(&cpus[0].rq_lock);
    deadline = worker->wait.deadline_ticks;
    spin_unlock(&cpus[0].rq_lock);
    arch_irq_restore(flags);

    now0 = atomic_load_acquire_u32(&cpus[0].timer_ticks);
    now1 = atomic_load_acquire_u32(&cpus[1].timer_ticks);
    tick_offset = now1 - now0;
    remaining = deadline - now0;

    console_printf("review-timeout: tick_offset=%u timeout=%u remaining=%u\n",
                   tick_offset, RTO_TIMEOUT_TICKS, remaining);

    /*
     * 构造该 bug 需要 CPU1 的 tick 域明显领先于 CPU0；
     * 否则旧域中过期的 deadline 恰好看起来仍然有效。
     */
    if (tick_offset <= RTO_TIMEOUT_TICKS)
        panic("review-timeout: tick offset too small (%u)", tick_offset);

    /*
     * 正确的重新睡眠最多只保留原始超时。有缺陷的实现会把 CPU1 的旧绝对
     * deadline 存入 CPU0 的 sleepq，使剩余时间多出一个 tick 域偏移。
     */
    if (remaining > RTO_TIMEOUT_TICKS + 5U)
        panic("review-timeout: migrated waiter kept stale timeout "
              "(remaining=%u timeout=%u offset=%u)",
              remaining, RTO_TIMEOUT_TICKS, tick_offset);
}

static void rto_release_and_join(struct rto_ctx *ctx, struct task *worker)
{
    int status;

    ctx->release = 1U;
    wait_queue_signal_all(&ctx->waitq, NULL, NULL);
    if (!task_join(worker, &status) || status != 0)
        panic("review-timeout: worker join failed status=%d", status);
    if (ctx->worker_cpu_after_wake != 0U || ctx->worker_released != 1U ||
        ctx->condition_calls < 3U)
        panic("review-timeout: worker final state cpu=%u released=%u calls=%u",
              ctx->worker_cpu_after_wake, ctx->worker_released,
              ctx->condition_calls);
}

static void rto_controller_entry(void *arg)
{
    struct rto_ctx *ctx = arg;
    struct task *worker;

    if (this_cpu()->cpu_index != 0U)
        panic("review-timeout: controller ran on cpu %u",
              this_cpu()->cpu_index);
    if (sched_current() != ctx->controller)
        panic("review-timeout: controller pointer mismatch");
    wait_queue_init(&ctx->waitq);

    /*
     * 场景 1：用 task_set_affinity() 显式迁移阻塞中的带超时等待者，
     * 然后在条件仍为假时唤醒它。
     */
    rto_reset_child_state(ctx);
    worker = rto_spawn_worker(ctx);
    if (!task_set_affinity(worker, 0U))
        panic("review-timeout: blocked worker migration failed");
    if (worker->cpu.affinity != 0U)
        panic("review-timeout: worker affinity did not change");
    wait_queue_signal_one(&ctx->waitq, NULL, NULL);
    rto_let_worker_reblock(ctx, worker);
    rto_check_deadline(worker);
    rto_release_and_join(ctx, worker);
    console_write("TEST PASS: review-timeout-migration\n");

    /*
     * 场景 2：让阻塞的等待者留在 CPU1，但解除其绑定。随后的提前唤醒会走
     * sched_unblock() 的唤醒放置路径，将其迁移到 CPU0，并且也必须重新
     * 换算本地超时。
     */
    rto_reset_child_state(ctx);
    worker = rto_spawn_worker(ctx);
    if (!task_set_affinity(worker, CPU_AFFINITY_ANY))
        panic("review-timeout: blocked worker unpin failed");
    if (worker->cpu.pinned || worker->cpu.affinity != RTO_WORKER_CPU)
        panic("review-timeout: worker unpin changed its cpu");
    wait_queue_signal_one(&ctx->waitq, NULL, NULL);
    rto_let_worker_reblock(ctx, worker);
    if (worker->cpu.affinity != 0U)
        panic("review-timeout: wake placement stayed on cpu %u",
              worker->cpu.affinity);
    rto_check_deadline(worker);
    rto_release_and_join(ctx, worker);
    console_write("TEST PASS: review-timeout-wake-placement\n");

    /*
     * 场景 3：迁移带超时的等待者但不发送信号。它仍然必须在目标 CPU 的
     * tick 域中到期其剩余超时（既不提前返回，也不等待旧 CPU 那大得多的
     * 偏移）。
     */
    rto_reset_child_state(ctx);
    worker = rto_spawn_worker(ctx);
    if (!task_set_affinity(worker, 0U))
        panic("review-timeout: timeout scenario migration failed");
    {
        uint32_t start = atomic_load_acquire_u32(&cpus[0].timer_ticks);
        uint32_t end;
        int status = -1;

        if (!task_join(worker, &status) || status != 0)
            panic("review-timeout: timeout scenario join failed");
        end = atomic_load_acquire_u32(&cpus[0].timer_ticks);
        if (ctx->worker_released != 2U || ctx->worker_cpu_after_wake != 0U)
            panic("review-timeout: timeout scenario state wake=%u rel=%u",
                  ctx->worker_cpu_after_wake, ctx->worker_released);
        if (end - start < RTO_TIMEOUT_TICKS / 2U ||
            end - start > RTO_TIMEOUT_TICKS + RTO_TIMEOUT_TICKS)
            panic("review-timeout: timeout scenario elapsed=%u",
                  end - start);
    }
    console_write("TEST PASS: review-timeout-timeout\n");
    console_write("TEST PASS: review-timeout\n");

    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_review_timeout(void)
{
    struct task *controller;

    if (CONFIG_SMP_CPUS < 2U)
        panic("review-timeout selftest requires SMP>=2");
    if (arch_irq_enabled())
        panic("review-timeout selftest requires a quiescent setup");
    if (!atomic_load_acquire_u32(&cpus[1].online) ||
        cpus[1].idle_task == NULL)
        panic("review-timeout: cpu 1 scheduler is not ready");

    task_init_boot();
    sched_init(&task_boot);

    /*
     * AP1 的定时器已经在运行。延迟 BSP 定时器启动，
     * 使 CPU1 的绝对 tick 域领先一个已知量。
     */
    arch_delay_ms(RTO_BSP_TIMER_DELAY_MS);
    timer_start();
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("review-timeout: timer/IF setup is wrong");

    rto.controller = NULL;
    rto.worker = NULL;
    rto.release = 0U;
    rto.worker_done = 0U;
    rto.worker_released = 0U;
    rto.worker_cpu_after_wake = 0xFFFFFFFFU;
    rto.condition_calls = 0U;

    controller = task_create_rt_on(0U, TASK_SCHED_FIFO, SCHED_RT_PRIO_MAX,
                                   rto_controller_entry, &rto,
                                   "review-timeout-main");
    if (controller == NULL)
        panic("review-timeout: task pool exhausted");
    rto.controller = controller;
    sched_enqueue(controller);
    sched_schedule();
    cpu_idle_loop();
}
