#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "kt/list.h"
#include "kt/mutex.h"
#include "panic.h"
#include "platform.h"
#include "kt/preempt.h"
#include "kt/sched.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/waitqueue.h"
#include "kt/types.h"

#define SMP_STRESS_ITERS 20000U
#define SMP_MUTEX_ITERS  128U

struct smp_test_ctx {
    kt_spinlock_t stress_lock;
    kt_wait_queue_t stress_wq;
    volatile uint32_t stress_done;
    volatile uint32_t stress_counter;

    kt_wait_queue_t wake_wq;
    volatile uint32_t wake_flag;
    kt_wait_queue_t wake_done_wq;
    volatile uint32_t wake_done;

    kt_wait_queue_t mutex_go_wq;
    volatile uint32_t mutex_go;
    kt_wait_queue_t mutex_done_wq;
    volatile uint32_t mutex_done;
    kt_mutex_t test_mutex;
    volatile uint32_t mutex_counter;

    kt_wait_queue_t park_wq;
    struct kt_task *controller;
    struct kt_task *stress[KT_CONFIG_SMP_CPUS];
    struct kt_task *wake_worker;
    struct kt_task *mutex_workers[2];
};

static struct smp_test_ctx smp_ctx;

static bool stress_done_ready(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    return ctx->stress_done == KT_CONFIG_SMP_CPUS;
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
    struct kt_task *cur = kt_sched_current();

    if (cur == NULL)
        panic("smp: no current task");
    if (cur->cpu.affinity != this_cpu()->cpu_index)
        panic("smp: task %u affinity=%u but running on cpu %u", cur->id,
              cur->cpu.affinity, this_cpu()->cpu_index);
}

static void park_forever(struct smp_test_ctx *ctx)
{
    if (kt_wait_queue_wait(&ctx->park_wq, never_ready, ctx, 0U))
        panic("smp: park condition became true");
    panic("smp: parked task returned");
}

static void stress_worker_entry(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    smp_check_current_cpu();

    for (uint32_t i = 0; i < SMP_STRESS_ITERS; i++) {
        kt_spin_lock(&ctx->stress_lock);
        ctx->stress_counter++;
        kt_spin_unlock(&ctx->stress_lock);
    }

    kt_wait_queue_signal_all(&ctx->stress_wq, mark_stress_done, ctx);
    park_forever(ctx);
}

static void wake_worker_entry(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    smp_check_current_cpu();

    if (!kt_wait_queue_wait(&ctx->wake_wq, wake_flag_ready, ctx, 0U))
        panic("smp: wake wait timed out");

    kt_wait_queue_signal_all(&ctx->wake_done_wq, mark_wake_done, ctx);
    park_forever(ctx);
}

static void mutex_worker_entry(void *arg)
{
    struct smp_test_ctx *ctx = arg;

    smp_check_current_cpu();

    if (!kt_wait_queue_wait(&ctx->mutex_go_wq, mutex_go_ready, ctx, 0U))
        panic("smp: mutex-go wait timed out");

    for (uint32_t i = 0; i < SMP_MUTEX_ITERS; i++) {
        uint32_t value;

        kt_mutex_lock(&ctx->test_mutex);
        value = ctx->mutex_counter;
        kt_sched_yield();
        ctx->mutex_counter = value + 1U;
        kt_mutex_unlock(&ctx->test_mutex);
        kt_sched_yield();
    }

    kt_wait_queue_signal_all(&ctx->mutex_done_wq, mark_mutex_done, ctx);
    park_forever(ctx);
}

static void wait_for_wake_worker_blocked(struct smp_test_ctx *ctx)
{
    for (;;) {
        uint64_t flags = arch_irq_save();
        bool blocked;

        kt_spin_lock(&kt_cpus[1].rq_lock);
        blocked = ctx->wake_worker->state == KT_TASK_STATE_BLOCKED &&
                  !ctx->wake_worker->cpu.on_cpu;
        kt_spin_unlock(&kt_cpus[1].rq_lock);
        arch_irq_restore(flags);

        if (blocked)
            return;
        arch_cpu_relax();
    }
}

static void smp_controller_entry(void *arg)
{
    struct smp_test_ctx *ctx = arg;
    struct kt_cpu *cpu = this_cpu();
    uint32_t stress_count;
    uint32_t ipi_before;
    uint32_t ipi_after;

    smp_check_current_cpu();
    if (cpu->cpu_index != 0U)
        panic("smp: controller not on cpu 0");

    /* 确保每个 CPU 的 LAPIC 定时器确实在持续产生 tick。 */
    for (;;) {
        bool all_ticking = true;

        for (uint32_t i = 0; i < KT_CONFIG_SMP_CPUS; i++) {
            if (kt_timer_ticks_of(i) == 0U) {
                all_ticking = false;
                break;
            }
        }
        if (all_ticking)
            break;
        kt_task_sleep_ticks(1U);
    }

    /* 跨 CPU 自旋锁压力测试。 */
    if (!kt_wait_queue_wait(&ctx->stress_wq, stress_done_ready, ctx, 0U))
        panic("smp: stress-done wait timed out");
    kt_spin_lock(&ctx->stress_lock);
    stress_count = ctx->stress_counter;
    kt_spin_unlock(&ctx->stress_lock);
    if (ctx->stress_done != KT_CONFIG_SMP_CPUS ||
        stress_count != KT_CONFIG_SMP_CPUS * SMP_STRESS_ITERS)
        panic("smp: spinlock stress done=%u counter=%u", ctx->stress_done,
              stress_count);

    /* 跨 CPU wait/wake：向真正阻塞的 CPU1 任务发送 IPI。 */
    wait_for_wake_worker_blocked(ctx);
    ipi_before = kt_atomic_load_acquire_u32(&host_cpus[1].resched_ipi_count);
    kt_wait_queue_signal_all(&ctx->wake_wq, set_wake_flag, ctx);
    if (!kt_wait_queue_wait(&ctx->wake_done_wq, wake_done_ready, ctx, 0U))
        panic("smp: wake-done wait timed out");
    ipi_after = kt_atomic_load_acquire_u32(&host_cpus[1].resched_ipi_count);
    if (ipi_after <= ipi_before)
        panic("smp: no reschedule IPI was sent to cpu 1");
    if (ctx->wake_done != 1U)
        panic("smp: wake worker did not finish");

    /* 跨 CPU 睡眠 mutex：在两个 CPU 上执行读—让出—写。 */
    kt_wait_queue_signal_all(&ctx->mutex_go_wq, set_mutex_go, ctx);
    if (!kt_wait_queue_wait(&ctx->mutex_done_wq, mutex_done_ready, ctx, 0U))
        panic("smp: mutex-done wait timed out");
    if (ctx->mutex_done != 2U ||
        ctx->mutex_counter != 2U * SMP_MUTEX_ITERS)
        panic("smp: mutex counter=%u done=%u", ctx->mutex_counter,
              ctx->mutex_done);
    if (ctx->test_mutex.owner != NULL ||
        !kt_list_is_empty(&ctx->test_mutex.waiters) ||
        ctx->test_mutex.lock.lock != 0U)
        panic("smp: mutex left inconsistent");

    /* 亲和性与 per-CPU 记账检查。 */
    for (uint32_t i = 0; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_atomic_load_acquire_u32(&kt_cpus[i].online) ||
            kt_cpus[i].idle_task == NULL)
            panic("smp: cpu %u is not ready", i);
        if (kt_timer_ticks_of(i) == 0U)
            panic("smp: cpu %u timer never ticked", i);
        if (!kt_task_check_canary(kt_cpus[i].idle_task))
            panic("smp: cpu %u idle stack canary corrupted", i);
        if (ctx->stress[i] == NULL || ctx->stress[i]->cpu.affinity != i)
            panic("smp: stress task %u affinity wrong", i);
        if (!kt_task_check_canary(ctx->stress[i]))
            panic("smp: stress task %u canary corrupted", i);
    }
    if (ctx->wake_worker->cpu.affinity != 1U ||
        ctx->mutex_workers[0]->cpu.affinity != 0U ||
        ctx->mutex_workers[1]->cpu.affinity != 1U)
        panic("smp: test task affinity wrong");
    if (!arch_irq_enabled() || !kt_preemptible() ||
        kt_sched_current() != ctx->controller ||
        ctx->controller->preempt_count != 0U ||
        ctx->controller->state != KT_TASK_STATE_RUNNING)
        panic("smp: controller context is wrong");
    if (!kt_task_check_canary(ctx->controller) ||
        !kt_task_check_canary(ctx->wake_worker) ||
        !kt_task_check_canary(ctx->mutex_workers[0]) ||
        !kt_task_check_canary(ctx->mutex_workers[1]))
        panic("smp: task stack canary corrupted");
    if (lapic_timer_masked())
        panic("smp: BSP LAPIC timer became masked");

    console_printf("smp: cpus=%u stress=%u mutex=%u resched1=%u\n",
                   KT_CONFIG_SMP_CPUS, stress_count, ctx->mutex_counter,
                   ipi_after - ipi_before);
    console_write("TEST PASS: smp-affinity\n");
    console_write("TEST PASS: smp-spinlock\n");
    console_write("TEST PASS: smp-ipi-wake\n");
    console_write("TEST PASS: smp-mutex\n");
    console_write("TEST PASS: smp\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

KT_NORETURN void selftest_smp(void)
{
    struct kt_task *stress[KT_CONFIG_SMP_CPUS];
    struct kt_task *controller;
    struct kt_task *wake_worker;
    struct kt_task *mutex_workers[2];

    if (KT_CONFIG_SMP_CPUS < 2U)
        panic("smp selftest requires SMP>=2");
    if (arch_irq_enabled())
        panic("smp selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    for (uint32_t i = 0; i < KT_CONFIG_SMP_CPUS; i++) {
        if (!kt_atomic_load_acquire_u32(&kt_cpus[i].online) ||
            kt_cpus[i].idle_task == NULL)
            panic("smp selftest: cpu %u scheduler is not ready", i);
    }

    kt_spinlock_init(&smp_ctx.stress_lock);
    kt_wait_queue_init(&smp_ctx.stress_wq);
    kt_wait_queue_init(&smp_ctx.wake_wq);
    kt_wait_queue_init(&smp_ctx.wake_done_wq);
    kt_wait_queue_init(&smp_ctx.mutex_go_wq);
    kt_wait_queue_init(&smp_ctx.mutex_done_wq);
    kt_wait_queue_init(&smp_ctx.park_wq);
    kt_mutex_init(&smp_ctx.test_mutex);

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

    controller = kt_task_create_on(0U, smp_controller_entry, &smp_ctx,
                                "smp-main");
    for (uint32_t i = 0; i < KT_CONFIG_SMP_CPUS; i++) {
        stress[i] = kt_task_create_on(i, stress_worker_entry, &smp_ctx,
                                   "smp-stress");
        smp_ctx.stress[i] = stress[i];
        if (stress[i] == NULL)
            panic("smp selftest: task pool exhausted for stress cpu %u", i);
    }
    wake_worker = kt_task_create_on(1U, wake_worker_entry, &smp_ctx, "smp-wake");
    mutex_workers[0] = kt_task_create_on(0U, mutex_worker_entry, &smp_ctx,
                                      "smp-mutex0");
    mutex_workers[1] = kt_task_create_on(1U, mutex_worker_entry, &smp_ctx,
                                      "smp-mutex1");
    if (controller == NULL || wake_worker == NULL ||
        mutex_workers[0] == NULL || mutex_workers[1] == NULL)
        panic("smp selftest: task pool exhausted");

    smp_ctx.controller = controller;
    smp_ctx.wake_worker = wake_worker;
    smp_ctx.mutex_workers[0] = mutex_workers[0];
    smp_ctx.mutex_workers[1] = mutex_workers[1];

    kt_sched_enqueue(controller);
    for (uint32_t i = 0; i < KT_CONFIG_SMP_CPUS; i++)
        kt_sched_enqueue(stress[i]);
    kt_sched_enqueue(wake_worker);
    kt_sched_enqueue(mutex_workers[0]);
    kt_sched_enqueue(mutex_workers[1]);

    kt_sched_schedule();
    cpu_idle_loop();
}
