#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "list.h"
#include "mutex.h"
#include "panic.h"
#include "platform.h"
#include "preempt.h"
#include "sched.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"
#include "waitqueue.h"
#include "types.h"

#define SMP_STRESS_ITERS 20000U
#define SMP_MUTEX_ITERS  128U

struct smp_test_ctx {
    spinlock_t stress_lock;
    wait_queue_t stress_wq;
    volatile uint32_t stress_done;
    volatile uint32_t stress_counter;

    wait_queue_t wake_wq;
    volatile uint32_t wake_flag;
    wait_queue_t wake_done_wq;
    volatile uint32_t wake_done;

    wait_queue_t mutex_go_wq;
    volatile uint32_t mutex_go;
    wait_queue_t mutex_done_wq;
    volatile uint32_t mutex_done;
    mutex_t test_mutex;
    volatile uint32_t mutex_counter;

    wait_queue_t park_wq;
    struct task *controller;
    struct task *stress[CONFIG_SMP_CPUS];
    struct task *wake_worker;
    struct task *mutex_workers[2];
};

static struct smp_test_ctx smp_ctx;

static bool stress_done_ready(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    return ctx->stress_done == CONFIG_SMP_CPUS;
}

static void mark_stress_done(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    ctx->stress_done++;
}

static bool wake_flag_ready(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    return ctx->wake_flag != 0U;
}

static void set_wake_flag(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    ctx->wake_flag = 1U;
}

static bool wake_done_ready(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    return ctx->wake_done != 0U;
}

static void mark_wake_done(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    ctx->wake_done = 1U;
}

static bool mutex_go_ready(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    return ctx->mutex_go != 0U;
}

static void set_mutex_go(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    ctx->mutex_go = 1U;
}

static bool mutex_done_ready(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    return ctx->mutex_done == 2U;
}

static void mark_mutex_done(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    ctx->mutex_done++;
}

static bool never_ready(void *arg)
{
    (void)arg;
    return false;
}

static void smp_check_current_cpu(void)
{
    struct task *cur = sched_current();

    if (cur == NULL)
        panic("smp: no current task");
    if (cur->cpu.affinity != this_cpu()->cpu_index)
        panic("smp: task %u affinity=%u but running on cpu %u", cur->id,
              cur->cpu.affinity, this_cpu()->cpu_index);
}

static void park_forever(struct smp_test_ctx *ctx)
{
    if (wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("smp: park condition became true");
    panic("smp: parked task returned");
}

static void stress_worker_entry(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    smp_check_current_cpu();

    for (uint32_t i = 0; i < SMP_STRESS_ITERS; i++) {
        spin_lock(&ctx->stress_lock);
        ctx->stress_counter++;
        spin_unlock(&ctx->stress_lock);
    }

    wait_queue_signal_all(&ctx->stress_wq, mark_stress_done, ctx);
    park_forever(ctx);
}

static void wake_worker_entry(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    smp_check_current_cpu();

    if (!wait_queue_wait(&ctx->wake_wq, wake_flag_ready, ctx, 0U))
        panic("smp: wake wait timed out");

    wait_queue_signal_all(&ctx->wake_done_wq, mark_wake_done, ctx);
    park_forever(ctx);
}

static void mutex_worker_entry(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    smp_check_current_cpu();

    if (!wait_queue_wait(&ctx->mutex_go_wq, mutex_go_ready, ctx, 0U))
        panic("smp: mutex-go wait timed out");

    for (uint32_t i = 0; i < SMP_MUTEX_ITERS; i++) {
        uint32_t value;

        mutex_lock(&ctx->test_mutex);
        value = ctx->mutex_counter;
        sched_yield();
        ctx->mutex_counter = value + 1U;
        mutex_unlock(&ctx->test_mutex);
        sched_yield();
    }

    wait_queue_signal_all(&ctx->mutex_done_wq, mark_mutex_done, ctx);
    park_forever(ctx);
}

static void wait_for_wake_worker_blocked(struct smp_test_ctx *ctx)
{
    for (;;) {
        uint64_t flags = arch_irq_save();
        bool blocked;

        spin_lock(&cpus[1].rq_lock);
        blocked = ctx->wake_worker->state == TASK_STATE_BLOCKED &&
                  !ctx->wake_worker->cpu.on_cpu;
        spin_unlock(&cpus[1].rq_lock);
        arch_irq_restore(flags);

        if (blocked)
            return;
        arch_cpu_relax();
    }
}

static void smp_controller_entry(void *arg)
{
    struct smp_test_ctx *ctx = arg;
    struct cpu *cpu = this_cpu();
    uint32_t stress_count;
    uint32_t ipi_before;
    uint32_t ipi_after;

    smp_check_current_cpu();
    if (cpu->cpu_index != 0U)
        panic("smp: controller not on cpu 0");

    /* Make sure every CPU's LAPIC timer is actually ticking. */
    for (;;) {
        bool all_ticking = true;

        for (uint32_t i = 0; i < CONFIG_SMP_CPUS; i++) {
            if (atomic_load_acquire_u32(&cpus[i].timer_ticks) == 0U) {
                all_ticking = false;
                break;
            }
        }
        if (all_ticking)
            break;
        task_sleep_ticks(1U);
    }

    /* Cross-CPU spinlock stress. */
    if (!wait_queue_wait(&ctx->stress_wq, stress_done_ready, ctx, 0U))
        panic("smp: stress-done wait timed out");
    spin_lock(&ctx->stress_lock);
    stress_count = ctx->stress_counter;
    spin_unlock(&ctx->stress_lock);
    if (ctx->stress_done != CONFIG_SMP_CPUS ||
        stress_count != CONFIG_SMP_CPUS * SMP_STRESS_ITERS)
        panic("smp: spinlock stress done=%u counter=%u", ctx->stress_done,
              stress_count);

    /* Cross-CPU wait/wake with an IPI to a genuinely blocked CPU1 task. */
    wait_for_wake_worker_blocked(ctx);
    ipi_before = atomic_load_acquire_u32(&cpus[1].resched_ipi_count);
    wait_queue_signal_all(&ctx->wake_wq, set_wake_flag, ctx);
    if (!wait_queue_wait(&ctx->wake_done_wq, wake_done_ready, ctx, 0U))
        panic("smp: wake-done wait timed out");
    ipi_after = atomic_load_acquire_u32(&cpus[1].resched_ipi_count);
    if (ipi_after <= ipi_before)
        panic("smp: no reschedule IPI was sent to cpu 1");
    if (ctx->wake_done != 1U)
        panic("smp: wake worker did not finish");

    /* Cross-CPU sleep mutex: read-yield-write on two CPUs. */
    wait_queue_signal_all(&ctx->mutex_go_wq, set_mutex_go, ctx);
    if (!wait_queue_wait(&ctx->mutex_done_wq, mutex_done_ready, ctx, 0U))
        panic("smp: mutex-done wait timed out");
    if (ctx->mutex_done != 2U ||
        ctx->mutex_counter != 2U * SMP_MUTEX_ITERS)
        panic("smp: mutex counter=%u done=%u", ctx->mutex_counter,
              ctx->mutex_done);
    if (ctx->test_mutex.owner != NULL ||
        !list_is_empty(&ctx->test_mutex.waiters) ||
        ctx->test_mutex.lock.lock != 0U)
        panic("smp: mutex left inconsistent");

    /* Affinity and per-CPU bookkeeping. */
    for (uint32_t i = 0; i < CONFIG_SMP_CPUS; i++) {
        if (!atomic_load_acquire_u32(&cpus[i].online) ||
            cpus[i].idle_task == NULL)
            panic("smp: cpu %u is not ready", i);
        if (atomic_load_acquire_u32(&cpus[i].timer_ticks) == 0U)
            panic("smp: cpu %u timer never ticked", i);
        if (!task_check_canary(cpus[i].idle_task))
            panic("smp: cpu %u idle stack canary corrupted", i);
        if (ctx->stress[i] == NULL || ctx->stress[i]->cpu.affinity != i)
            panic("smp: stress task %u affinity wrong", i);
        if (!task_check_canary(ctx->stress[i]))
            panic("smp: stress task %u canary corrupted", i);
    }
    if (ctx->wake_worker->cpu.affinity != 1U ||
        ctx->mutex_workers[0]->cpu.affinity != 0U ||
        ctx->mutex_workers[1]->cpu.affinity != 1U)
        panic("smp: test task affinity wrong");
    if (!arch_irq_enabled() || !preemptible() ||
        sched_current() != ctx->controller ||
        ctx->controller->preempt_count != 0U ||
        ctx->controller->state != TASK_STATE_RUNNING)
        panic("smp: controller context is wrong");
    if (!task_check_canary(ctx->controller) ||
        !task_check_canary(ctx->wake_worker) ||
        !task_check_canary(ctx->mutex_workers[0]) ||
        !task_check_canary(ctx->mutex_workers[1]))
        panic("smp: task stack canary corrupted");
    if (lapic_timer_masked())
        panic("smp: BSP LAPIC timer became masked");

    console_printf("smp: cpus=%u stress=%u mutex=%u resched1=%u\n",
                   CONFIG_SMP_CPUS, stress_count, ctx->mutex_counter,
                   ipi_after - ipi_before);
    console_write("TEST PASS: smp-affinity\n");
    console_write("TEST PASS: smp-spinlock\n");
    console_write("TEST PASS: smp-ipi-wake\n");
    console_write("TEST PASS: smp-mutex\n");
    console_write("TEST PASS: smp\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_smp(void)
{
    struct task *stress[CONFIG_SMP_CPUS];
    struct task *controller;
    struct task *wake_worker;
    struct task *mutex_workers[2];

    if (CONFIG_SMP_CPUS < 2U)
        panic("smp selftest requires SMP>=2");
    if (arch_irq_enabled())
        panic("smp selftest requires a quiescent setup");

    task_init_boot();
    sched_init(&task_boot);
    timer_start();

    for (uint32_t i = 0; i < CONFIG_SMP_CPUS; i++) {
        if (!atomic_load_acquire_u32(&cpus[i].online) ||
            cpus[i].idle_task == NULL)
            panic("smp selftest: cpu %u scheduler is not ready", i);
    }

    spinlock_init(&smp_ctx.stress_lock);
    wait_queue_init(&smp_ctx.stress_wq);
    wait_queue_init(&smp_ctx.wake_wq);
    wait_queue_init(&smp_ctx.wake_done_wq);
    wait_queue_init(&smp_ctx.mutex_go_wq);
    wait_queue_init(&smp_ctx.mutex_done_wq);
    wait_queue_init(&smp_ctx.park_wq);
    mutex_init(&smp_ctx.test_mutex);

    smp_ctx.stress_done = 0U;
    smp_ctx.stress_counter = 0U;
    smp_ctx.wake_flag = 0U;
    smp_ctx.wake_done = 0U;
    smp_ctx.mutex_go = 0U;
    smp_ctx.mutex_done = 0U;
    smp_ctx.mutex_counter = 0U;
    smp_ctx.controller = NULL;
    smp_ctx.wake_worker = NULL;
    smp_ctx.mutex_workers[0] = NULL;
    smp_ctx.mutex_workers[1] = NULL;

    controller = task_create_on(0U, smp_controller_entry, &smp_ctx,
                                "smp-main");
    for (uint32_t i = 0; i < CONFIG_SMP_CPUS; i++) {
        stress[i] = task_create_on(i, stress_worker_entry, &smp_ctx,
                                   "smp-stress");
        smp_ctx.stress[i] = stress[i];
        if (stress[i] == NULL)
            panic("smp selftest: task pool exhausted for stress cpu %u", i);
    }
    wake_worker = task_create_on(1U, wake_worker_entry, &smp_ctx, "smp-wake");
    mutex_workers[0] = task_create_on(0U, mutex_worker_entry, &smp_ctx,
                                      "smp-mutex0");
    mutex_workers[1] = task_create_on(1U, mutex_worker_entry, &smp_ctx,
                                      "smp-mutex1");
    if (controller == NULL || wake_worker == NULL ||
        mutex_workers[0] == NULL || mutex_workers[1] == NULL)
        panic("smp selftest: task pool exhausted");

    smp_ctx.controller = controller;
    smp_ctx.wake_worker = wake_worker;
    smp_ctx.mutex_workers[0] = mutex_workers[0];
    smp_ctx.mutex_workers[1] = mutex_workers[1];

    sched_enqueue(controller);
    for (uint32_t i = 0; i < CONFIG_SMP_CPUS; i++)
        sched_enqueue(stress[i]);
    sched_enqueue(wake_worker);
    sched_enqueue(mutex_workers[0]);
    sched_enqueue(mutex_workers[1]);

    sched_schedule();
    cpu_idle_loop();
}
