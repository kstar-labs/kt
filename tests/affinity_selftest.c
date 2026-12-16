#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "delay.h"
#include "lapic.h"
#include "kt/list.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

#define AFFINITY_BLOCKED_TIMEOUT_TICKS 200U

struct affinity_test_ctx {
    kt_wait_queue_t ready_done_wq;
    kt_wait_queue_t blocked_done_wq;
    kt_wait_queue_t timeout_wq;
    kt_wait_queue_t park_wq;
    volatile uint32_t ready_done;
    volatile uint32_t blocked_done;
    struct kt_task *controller;
    struct kt_task *ready_worker;
    struct kt_task *blocked_worker;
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
    struct kt_task *cur = kt_sched_current();

    if (cur == NULL)
        panic("affinity: no current task");
    if (this_cpu()->cpu_index != expected)
        panic("affinity: task %u ran on cpu %u, expected %u", cur->id,
              this_cpu()->cpu_index, expected);
    if (cur->cpu.affinity != expected)
        panic("affinity: task %u affinity %u, expected %u", cur->id,
              cur->cpu.affinity, expected);
    if (cur->sched.class != &kt_sched_class_fair)
        panic("affinity: task %u is not in the fair class", cur->id);
}

static void park_forever(struct affinity_test_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("affinity: park condition became true");
    panic("affinity: parked task returned");
}

static void ready_worker_entry(void *arg)
{
    struct affinity_test_ctx *ctx = arg;

    affinity_check_current_cpu(1U);
    kt_wait_queue_signal_all(&ctx->ready_done_wq, mark_ready_done, ctx);
    park_forever(ctx);
}

static void blocked_worker_entry(void *arg)
{
    struct affinity_test_ctx *ctx = arg;

    /*
     * 该任务初始固定在 CPU1（pinned），并以 tick 超时进入阻塞。控制任务
     * 在它处于 BLOCKED 时将其亲和性迁移到 CPU0；随后必须在 sleepq 项和
     * deadline 都被搬移后，于 CPU0 上被超时唤醒。
     */
    affinity_check_current_cpu(1U);
    if (kt_wait_queue_wait(&ctx->timeout_wq, never_ready, ctx,
                        AFFINITY_BLOCKED_TIMEOUT_TICKS))
        panic("affinity: timeout condition became true");

    affinity_check_current_cpu(0U);
    kt_wait_queue_signal_all(&ctx->blocked_done_wq, mark_blocked_done, ctx);
    park_forever(ctx);
}

static void wait_task_blocked_offcpu(struct kt_task *task, uint32_t cpu)
{
    for (;;) {
        uint64_t flags = arch_irq_save();
        bool blocked;

        kt_spin_lock(&kt_cpus[cpu].rq_lock);
        blocked = task->state == KT_TASK_STATE_BLOCKED && !task->cpu.on_cpu &&
                  !task->cpu.switching_out;
        kt_spin_unlock(&kt_cpus[cpu].rq_lock);
        arch_irq_restore(flags);

        if (blocked)
            return;
        arch_cpu_relax();
    }
}

static void affinity_controller_entry(void *arg)
{
    struct affinity_test_ctx *ctx = arg;
    struct kt_cpu *cpu = this_cpu();
    struct kt_task *cur = kt_sched_current();
    uint32_t ipi_before;
    uint32_t remaining_before;
    uint32_t remaining_after;
    uint64_t flags;

    if (cpu->cpu_index != 0U || cur != ctx->controller)
        panic("affinity: controller is on the wrong cpu/task");
    if (cur->sched.class != &kt_sched_class_fair)
        panic("affinity: controller is not fair");

    /*
     * 在阶段 7c 的 stop/remote 协调工作完成前，尚不支持迁移正在运行的
     * 任务；该 API 必须拒绝这种请求且不改动亲和性。非法 CPU ID 也同样
     * 会被拒绝。
     */
    if (kt_task_set_affinity(cur, 1U))
        panic("affinity: running task was migrated");
    if (cur->cpu.affinity != 0U)
        panic("affinity: running task affinity changed");
    if (kt_task_set_affinity(cur, KT_CONFIG_SMP_CPUS))
        panic("affinity: invalid cpu was accepted");
    if (cur->cpu.affinity != 0U)
        panic("affinity: invalid-cpu call changed affinity");
    console_write("TEST PASS: affinity-running-reject\n");

    /*
     * READY 迁移：先把 worker 放入 CPU0 的 fair 队列，再在它运行前迁到
     * CPU1。亲和性变更必须使用 CPU1 的 rq_lock，并发送 reschedule IPI；
     * worker 会检查自己确实运行在 CPU1 上。
     */
    flags = arch_irq_save();
    ctx->ready_worker = kt_task_create_on(0U, ready_worker_entry, ctx,
                                       "aff-ready");
    if (ctx->ready_worker == NULL)
        panic("affinity: task pool exhausted");
    kt_sched_enqueue(ctx->ready_worker);
    if (!ctx->ready_worker->sched.on_rq ||
        !kt_list_contains(&kt_cpus[0].runq, &ctx->ready_worker->links.run))
        panic("affinity: ready worker was not queued on cpu0");

    ipi_before = kt_atomic_load_acquire_u32(&host_cpus[1].resched_ipi_count);
    if (!kt_task_set_affinity(ctx->ready_worker, 1U))
        panic("affinity: READY migration failed");
    if (ctx->ready_worker->cpu.affinity != 1U)
        panic("affinity: READY migration did not update affinity");
    if (kt_list_contains(&kt_cpus[0].runq, &ctx->ready_worker->links.run))
        panic("affinity: READY worker remained on cpu0 runq");
    arch_irq_restore(flags);

    if (!kt_wait_queue_wait(&ctx->ready_done_wq, ready_done_ready, ctx, 0U))
        panic("affinity: ready-done wait failed");
    if (ctx->ready_done != 1U ||
        kt_atomic_load_acquire_u32(&host_cpus[1].resched_ipi_count) <= ipi_before)
        panic("affinity: no reschedule IPI for READY migration");
    if (!kt_task_check_canary(ctx->ready_worker))
        panic("affinity: READY worker canary corrupted");
    console_write("TEST PASS: affinity-ready\n");

    /*
     * BLOCKED 迁移：worker 从 CPU1 启动，并以 tick 超时阻塞。在它处于
     * off-CPU 状态时将其迁移到 CPU0；超时必须随之搬到 CPU0 的 sleepq
     * （deadline 重基到 CPU0 的 tick 域），并让它在 CPU0 上被唤醒。
     */
    ctx->blocked_worker = kt_task_create_on(1U, blocked_worker_entry, ctx,
                                         "aff-blocked");
    if (ctx->blocked_worker == NULL)
        panic("affinity: task pool exhausted");
    kt_sched_enqueue(ctx->blocked_worker);
    wait_task_blocked_offcpu(ctx->blocked_worker, 1U);
    if (!ctx->blocked_worker->wait.timed)
        panic("affinity: blocked worker has no active timeout");

    /*
     * 记录 CPU1 tick 域中剩余的 timeout，然后验证搬迁后的 deadline 已
     * 重基到 CPU0（刻意设置了偏移）的 tick 域中。
     */
    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[1].rq_lock);
    {
        uint32_t source_now =
            kt_timer_ticks_of(1);
        remaining_before =
            kt_timer_tick_reached(source_now, ctx->blocked_worker->wait.deadline_ticks)
                ? 0U
                : ctx->blocked_worker->wait.deadline_ticks - source_now;
    }
    kt_spin_unlock(&kt_cpus[1].rq_lock);
    arch_irq_restore(flags);

    if (!kt_task_set_affinity(ctx->blocked_worker, 0U))
        panic("affinity: BLOCKED migration failed");
    if (ctx->blocked_worker->cpu.affinity != 0U)
        panic("affinity: BLOCKED migration did not update affinity");

    flags = arch_irq_save();
    kt_spin_lock(&kt_cpus[0].rq_lock);
    {
        uint32_t target_now =
            kt_timer_ticks_of(0);
        remaining_after =
            kt_timer_tick_reached(target_now, ctx->blocked_worker->wait.deadline_ticks)
                ? 0U
                : ctx->blocked_worker->wait.deadline_ticks - target_now;
    }
    kt_spin_unlock(&kt_cpus[0].rq_lock);
    arch_irq_restore(flags);

    if ((int64_t)remaining_after - (int64_t)remaining_before < -40 ||
        (int64_t)remaining_after - (int64_t)remaining_before > 40)
        panic("affinity: timeout was not rebased before=%u after=%u",
              remaining_before, remaining_after);

    if (!kt_wait_queue_wait(&ctx->blocked_done_wq, blocked_done_ready, ctx, 0U))
        panic("affinity: blocked-done wait failed");
    if (ctx->blocked_done != 1U)
        panic("affinity: blocked worker did not finish");
    if (!kt_task_check_canary(ctx->blocked_worker))
        panic("affinity: blocked worker canary corrupted");

    if (kt_task_boot.sched.class != &kt_sched_class_idle ||
        ctx->ready_worker->cpu.affinity != 1U ||
        ctx->blocked_worker->cpu.affinity != 0U)
        panic("affinity: final class/affinity state is wrong");

    console_printf("affinity: cpus=%u timeout_ticks=%u resched1=%u\n",
                   KT_CONFIG_SMP_CPUS, AFFINITY_BLOCKED_TIMEOUT_TICKS,
                   kt_atomic_load_acquire_u32(&host_cpus[1].resched_ipi_count) -
                       ipi_before);
    console_write("TEST PASS: affinity-blocked\n");
    console_write("TEST PASS: affinity\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_affinity(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS < 2U)
        panic("affinity selftest requires SMP>=2");
    if (arch_irq_enabled())
        panic("affinity selftest requires a quiescent setup");

    /*
     * 让 AP 的 timer 先运行一段时间，再启动 CPU0 的 timer。这样各 CPU 的
     * timer_ticks 域之间会产生可测量的偏移，使 BLOCKED 迁移测试能够发现
     * 遗漏的 deadline 重基。
     */
    arch_delay_ms(100U);

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_atomic_load_acquire_u32(&kt_cpus[i].online) ||
            kt_cpus[i].idle_task == NULL)
            panic("affinity selftest: cpu %u scheduler is not ready", i);
    }

    kt_wait_queue_init(&affinity_ctx.ready_done_wq);
    kt_wait_queue_init(&affinity_ctx.blocked_done_wq);
    kt_wait_queue_init(&affinity_ctx.timeout_wq);
    kt_wait_queue_init(&affinity_ctx.park_wq);
    affinity_ctx.ready_done = 0U;
    affinity_ctx.blocked_done = 0U;
    affinity_ctx.controller = NULL;
    affinity_ctx.ready_worker = NULL;
    affinity_ctx.blocked_worker = NULL;

    controller = kt_task_create_on(0U, affinity_controller_entry, &affinity_ctx,
                                "aff-main");
    if (controller == NULL)
        panic("affinity selftest: task pool exhausted");
    affinity_ctx.controller = controller;
    kt_sched_enqueue(controller);

    kt_sched_schedule();
    cpu_idle_loop();
}
