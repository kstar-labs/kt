#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "delay.h"
#include "lapic.h"
#include "list.h"
#include "panic.h"
#include "platform.h"
#include "sched.h"
#include "sched_class.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"
#include "waitqueue.h"
#include "types.h"

#define AFFINITY_BLOCKED_TIMEOUT_TICKS 200U

struct affinity_test_ctx {
    wait_queue_t ready_done_wq;
    wait_queue_t blocked_done_wq;
    wait_queue_t timeout_wq;
    wait_queue_t park_wq;
    volatile uint32_t ready_done;
    volatile uint32_t blocked_done;
    struct task *controller;
    struct task *ready_worker;
    struct task *blocked_worker;
};

static struct affinity_test_ctx affinity_ctx;

static bool ready_done_ready(void *arg)
{
    struct affinity_test_ctx *ctx = arg;

    return ctx->ready_done != 0U;
}

static void mark_ready_done(void *arg)
{
    struct affinity_test_ctx *ctx = arg;

    ctx->ready_done = 1U;
}

static bool blocked_done_ready(void *arg)
{
    struct affinity_test_ctx *ctx = arg;

    return ctx->blocked_done != 0U;
}

static void mark_blocked_done(void *arg)
{
    struct affinity_test_ctx *ctx = arg;

    ctx->blocked_done = 1U;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void affinity_check_current_cpu(uint32_t expected)
{
    struct task *cur = sched_current();

    if (cur == NULL)
        panic("affinity: no current task");
    if (this_cpu()->cpu_index != expected)
        panic("affinity: task %u ran on cpu %u, expected %u", cur->id,
              this_cpu()->cpu_index, expected);
    if (cur->cpu.affinity != expected)
        panic("affinity: task %u affinity %u, expected %u", cur->id,
              cur->cpu.affinity, expected);
    if (cur->sched.class != &sched_class_fair)
        panic("affinity: task %u is not in the fair class", cur->id);
}

static void park_forever(struct affinity_test_ctx *ctx)
{
    if (wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("affinity: park condition became true");
    panic("affinity: parked task returned");
}

static void ready_worker_entry(void *arg)
{
    struct affinity_test_ctx *ctx = arg;

    affinity_check_current_cpu(1U);
    wait_queue_signal_all(&ctx->ready_done_wq, mark_ready_done, ctx);
    park_forever(ctx);
}

static void blocked_worker_entry(void *arg)
{
    struct affinity_test_ctx *ctx = arg;

    /*
     * It starts pinned to CPU1 and blocks with a tick timeout.  The
     * controller moves its affinity to CPU0 while it is BLOCKED; the timeout
     * must then wake it on CPU0 after its sleepq entry/deadline was moved.
     */
    affinity_check_current_cpu(1U);
    if (wait_queue_wait(&ctx->timeout_wq, never_ready, ctx,
                        AFFINITY_BLOCKED_TIMEOUT_TICKS))
        panic("affinity: timeout condition became true");

    affinity_check_current_cpu(0U);
    wait_queue_signal_all(&ctx->blocked_done_wq, mark_blocked_done, ctx);
    park_forever(ctx);
}

static void wait_task_blocked_offcpu(struct task *task, uint32_t cpu)
{
    for (;;) {
        uint64_t flags = arch_irq_save();
        bool blocked;

        spin_lock(&cpus[cpu].rq_lock);
        blocked = task->state == TASK_STATE_BLOCKED && !task->cpu.on_cpu &&
                  !task->cpu.switching_out;
        spin_unlock(&cpus[cpu].rq_lock);
        arch_irq_restore(flags);

        if (blocked)
            return;
        arch_cpu_relax();
    }
}

static void affinity_controller_entry(void *arg)
{
    struct affinity_test_ctx *ctx = arg;
    struct cpu *cpu = this_cpu();
    struct task *cur = sched_current();
    uint32_t ipi_before;
    uint32_t remaining_before;
    uint32_t remaining_after;
    uint64_t flags;

    if (cpu->cpu_index != 0U || cur != ctx->controller)
        panic("affinity: controller is on the wrong cpu/task");
    if (cur->sched.class != &sched_class_fair)
        panic("affinity: controller is not fair");

    /*
     * Running-task migration is not supported until the stop/remote
     * coordination work of 7c; the API must reject it without changing
     * affinity.  Invalid CPU ids are rejected likewise.
     */
    if (task_set_affinity(cur, 1U))
        panic("affinity: running task was migrated");
    if (cur->cpu.affinity != 0U)
        panic("affinity: running task affinity changed");
    if (task_set_affinity(cur, CONFIG_SMP_CPUS))
        panic("affinity: invalid cpu was accepted");
    if (cur->cpu.affinity != 0U)
        panic("affinity: invalid-cpu call changed affinity");
    console_write("TEST PASS: affinity-running-reject\n");

    /*
     * READY migration: put a worker on CPU0's fair queue, then move it to
     * CPU1 before it can run.  The affinity change must use CPU1's rq_lock
     * and send a reschedule IPI; the worker checks it actually runs on CPU1.
     */
    flags = arch_irq_save();
    ctx->ready_worker = task_create_on(0U, ready_worker_entry, ctx,
                                       "aff-ready");
    if (ctx->ready_worker == NULL)
        panic("affinity: task pool exhausted");
    sched_enqueue(ctx->ready_worker);
    if (!ctx->ready_worker->sched.on_rq ||
        !list_contains(&cpus[0].runq, &ctx->ready_worker->links.run))
        panic("affinity: ready worker was not queued on cpu0");

    ipi_before = atomic_load_acquire_u32(&cpus[1].resched_ipi_count);
    if (!task_set_affinity(ctx->ready_worker, 1U))
        panic("affinity: READY migration failed");
    if (ctx->ready_worker->cpu.affinity != 1U)
        panic("affinity: READY migration did not update affinity");
    if (list_contains(&cpus[0].runq, &ctx->ready_worker->links.run))
        panic("affinity: READY worker remained on cpu0 runq");
    arch_irq_restore(flags);

    if (!wait_queue_wait(&ctx->ready_done_wq, ready_done_ready, ctx, 0U))
        panic("affinity: ready-done wait failed");
    if (ctx->ready_done != 1U ||
        atomic_load_acquire_u32(&cpus[1].resched_ipi_count) <= ipi_before)
        panic("affinity: no reschedule IPI for READY migration");
    if (!task_check_canary(ctx->ready_worker))
        panic("affinity: READY worker canary corrupted");
    console_write("TEST PASS: affinity-ready\n");

    /*
     * BLOCKED migration: worker starts on CPU1 and blocks with a tick
     * timeout.  Move it to CPU0 while it is off-CPU; the timeout must move
     * to CPU0's sleepq (deadline rebased to CPU0 ticks) and wake it there.
     */
    ctx->blocked_worker = task_create_on(1U, blocked_worker_entry, ctx,
                                         "aff-blocked");
    if (ctx->blocked_worker == NULL)
        panic("affinity: task pool exhausted");
    sched_enqueue(ctx->blocked_worker);
    wait_task_blocked_offcpu(ctx->blocked_worker, 1U);
    if (!ctx->blocked_worker->wait.timed)
        panic("affinity: blocked worker has no active timeout");

    /*
     * Remember the remaining timeout in CPU1's tick domain, then verify the
     * moved deadline is rebased into CPU0's (deliberately offset) domain.
     */
    flags = arch_irq_save();
    spin_lock(&cpus[1].rq_lock);
    {
        uint32_t source_now =
            atomic_load_acquire_u32(&cpus[1].timer_ticks);
        remaining_before =
            timer_tick_reached(source_now, ctx->blocked_worker->wait.deadline_ticks)
                ? 0U
                : ctx->blocked_worker->wait.deadline_ticks - source_now;
    }
    spin_unlock(&cpus[1].rq_lock);
    arch_irq_restore(flags);

    if (!task_set_affinity(ctx->blocked_worker, 0U))
        panic("affinity: BLOCKED migration failed");
    if (ctx->blocked_worker->cpu.affinity != 0U)
        panic("affinity: BLOCKED migration did not update affinity");

    flags = arch_irq_save();
    spin_lock(&cpus[0].rq_lock);
    {
        uint32_t target_now =
            atomic_load_acquire_u32(&cpus[0].timer_ticks);
        remaining_after =
            timer_tick_reached(target_now, ctx->blocked_worker->wait.deadline_ticks)
                ? 0U
                : ctx->blocked_worker->wait.deadline_ticks - target_now;
    }
    spin_unlock(&cpus[0].rq_lock);
    arch_irq_restore(flags);

    if ((int64_t)remaining_after - (int64_t)remaining_before < -40 ||
        (int64_t)remaining_after - (int64_t)remaining_before > 40)
        panic("affinity: timeout was not rebased before=%u after=%u",
              remaining_before, remaining_after);

    if (!wait_queue_wait(&ctx->blocked_done_wq, blocked_done_ready, ctx, 0U))
        panic("affinity: blocked-done wait failed");
    if (ctx->blocked_done != 1U)
        panic("affinity: blocked worker did not finish");
    if (!task_check_canary(ctx->blocked_worker))
        panic("affinity: blocked worker canary corrupted");

    if (task_boot.sched.class != &sched_class_idle ||
        ctx->ready_worker->cpu.affinity != 1U ||
        ctx->blocked_worker->cpu.affinity != 0U)
        panic("affinity: final class/affinity state is wrong");

    console_printf("affinity: cpus=%u timeout_ticks=%u resched1=%u\n",
                   CONFIG_SMP_CPUS, AFFINITY_BLOCKED_TIMEOUT_TICKS,
                   atomic_load_acquire_u32(&cpus[1].resched_ipi_count) -
                       ipi_before);
    console_write("TEST PASS: affinity-blocked\n");
    console_write("TEST PASS: affinity\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_affinity(void)
{
    struct task *controller;

    if (CONFIG_SMP_CPUS < 2U)
        panic("affinity selftest requires SMP>=2");
    if (arch_irq_enabled())
        panic("affinity selftest requires a quiescent setup");

    /*
     * Let AP timers run for a while before CPU0's timer starts.  This gives
     * the per-CPU timer_ticks domains a measurable offset so the BLOCKED
     * migration test can detect a missed deadline rebase.
     */
    arch_delay_ms(100U);

    task_init_boot();
    sched_init(&task_boot);
    timer_start();

    for (uint32_t i = 0U; i < CONFIG_SMP_CPUS; i++) {
        if (!atomic_load_acquire_u32(&cpus[i].online) ||
            cpus[i].idle_task == NULL)
            panic("affinity selftest: cpu %u scheduler is not ready", i);
    }

    wait_queue_init(&affinity_ctx.ready_done_wq);
    wait_queue_init(&affinity_ctx.blocked_done_wq);
    wait_queue_init(&affinity_ctx.timeout_wq);
    wait_queue_init(&affinity_ctx.park_wq);
    affinity_ctx.ready_done = 0U;
    affinity_ctx.blocked_done = 0U;
    affinity_ctx.controller = NULL;
    affinity_ctx.ready_worker = NULL;
    affinity_ctx.blocked_worker = NULL;

    controller = task_create_on(0U, affinity_controller_entry, &affinity_ctx,
                                "aff-main");
    if (controller == NULL)
        panic("affinity selftest: task pool exhausted");
    affinity_ctx.controller = controller;
    sched_enqueue(controller);

    sched_schedule();
    cpu_idle_loop();
}
