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
 * Review regression: a timed wait_queue waiter that is migrated while blocked
 * and then woken with a false condition must preserve the remaining timeout
 * in the new CPU's tick domain.  The BSP deliberately starts its timer later
 * than the AP so the two tick counters have a large, deterministic offset.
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

static void rto_controller_entry(void *arg)
{
    struct rto_ctx *ctx = arg;
    struct task *worker;
    uint32_t start;
    uint32_t deadline;
    uint32_t remaining;
    uint32_t tick_offset;
    uint32_t now0;
    uint32_t now1;
    uint64_t flags;
    int status;

    if (this_cpu()->cpu_index != 0U)
        panic("review-timeout: controller ran on cpu %u",
              this_cpu()->cpu_index);
    if (sched_current() != ctx->controller)
        panic("review-timeout: controller pointer mismatch");

    wait_queue_init(&ctx->waitq);
    worker = task_create_on(RTO_WORKER_CPU, rto_worker_entry, ctx,
                            "review-timeout-worker");
    if (worker == NULL)
        panic("review-timeout: task pool exhausted");
    ctx->worker = worker;
    sched_enqueue(worker);

    if (!rto_wait_blocked(worker, RTO_WORKER_CPU, RTO_STATE_TIMEOUT_TICKS))
        panic("review-timeout: worker did not block");
    if (!worker->wait.timed)
        panic("review-timeout: worker has no active timeout");

    /*
     * Move the blocked timed waiter from CPU1 to CPU0.  task_set_affinity()
     * moves the sleepq node and rebases wait.deadline_ticks into CPU0's tick
     * domain.  A pure wake with the condition still false makes the waiter
     * run and go back to sleep.
     */
    if (!task_set_affinity(worker, 0U))
        panic("review-timeout: blocked worker migration failed");
    if (worker->cpu.affinity != 0U)
        panic("review-timeout: worker affinity did not change");

    wait_queue_signal_one(&ctx->waitq, NULL, NULL);

    /*
     * The controller is RT FIFO and must block periodically so the fair
     * worker can run, observe the false condition, and re-enter the wait.
     */
    start = atomic_load_acquire_u32(&cpus[0].timer_ticks);
    for (;;) {
        uint32_t now;

        if (ctx->worker_done)
            panic("review-timeout: worker exited early");
        if (rto_blocked_offcpu(worker, 0U) && ctx->condition_calls >= 2U)
            break;
        now = atomic_load_acquire_u32(&cpus[0].timer_ticks);
        if (timer_tick_reached(now, start + RTO_STATE_TIMEOUT_TICKS))
            panic("review-timeout: worker did not re-enter wait");
        task_sleep_ticks(1U);
    }

    flags = arch_irq_save();
    spin_lock(&cpus[0].rq_lock);
    deadline = worker->wait.deadline_ticks;
    spin_unlock(&cpus[0].rq_lock);
    arch_irq_restore(flags);

    now0 = atomic_load_acquire_u32(&cpus[0].timer_ticks);
    now1 = atomic_load_acquire_u32(&cpus[1].timer_ticks);
    tick_offset = now1 - now0;
    remaining = deadline - now0;

    console_printf("review-timeout: tick_offset=%u timeout=%u remaining=%u "
                   "cond_calls=%u\n", tick_offset, RTO_TIMEOUT_TICKS,
                   remaining, ctx->condition_calls);

    /*
     * Constructing the bug requires CPU1's tick domain to be well ahead of
     * CPU0's; otherwise the stale old-domain deadline happens to look valid.
     */
    if (tick_offset <= RTO_TIMEOUT_TICKS)
        panic("review-timeout: tick offset too small (%u)", tick_offset);

    /*
     * A correct re-sleep keeps at most the original timeout.  The buggy
     * implementation stores CPU1's old absolute deadline into CPU0's sleepq,
     * making remaining bigger by the tick-domain offset.
     */
    if (remaining > RTO_TIMEOUT_TICKS + 5U)
        panic("review-timeout: migrated waiter kept stale timeout "
              "(remaining=%u timeout=%u offset=%u)",
              remaining, RTO_TIMEOUT_TICKS, tick_offset);

    ctx->release = 1U;
    wait_queue_signal_all(&ctx->waitq, NULL, NULL);
    if (!task_join(worker, &status) || status != 0)
        panic("review-timeout: worker join failed status=%d", status);
    if (ctx->worker_cpu_after_wake != 0U || ctx->worker_released != 1U ||
        ctx->condition_calls < 3U)
        panic("review-timeout: worker final state cpu=%u released=%u calls=%u",
              ctx->worker_cpu_after_wake, ctx->worker_released,
              ctx->condition_calls);

    console_write("TEST PASS: review-timeout-migration\n");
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
     * AP1's timer is already running.  Delay BSP timer startup so CPU1's
     * absolute tick domain is ahead by a known amount.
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
