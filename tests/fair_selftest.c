#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "sched.h"
#include "sched_class.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"
#include "types.h"

#define FAIR_TEST_WORKERS 3U
#define FAIR_WINDOW_TICKS 200U

struct fair_worker_arg {
    uint32_t index;
    volatile uint64_t loops;
};

struct fair_test_ctx {
    struct task *controller;
    struct task *workers[FAIR_TEST_WORKERS];
    struct fair_worker_arg args[FAIR_TEST_WORKERS];
};

static struct fair_test_ctx fair_ctx;

static void fair_worker_entry(void *arg)
{
    struct fair_worker_arg *worker = arg;

    if (this_cpu()->cpu_index != 0U)
        panic("fair: worker %u ran on cpu %u", worker->index,
              this_cpu()->cpu_index);

    for (;;)
        worker->loops++;
}

static void fair_controller_entry(void *arg)
{
    struct fair_test_ctx *ctx = arg;
    struct cpu *cpu = this_cpu();
    struct task *cur = sched_current();
    uint64_t flags;
    uint32_t start;
    uint32_t end;
    uint64_t a;
    uint64_t b;
    uint64_t c;

    if (cpu->cpu_index != 0U || cur != ctx->controller)
        panic("fair: controller is on the wrong cpu/task");
    if (cur->sched.class != &sched_class_fair)
        panic("fair: controller is not in the fair class");
    if (task_boot.sched.class != &sched_class_idle)
        panic("fair: idle task is not in the idle class");

    /*
     * Enqueue all workers without an intervening tick so their first run
     * counters and the measurement window start from the same point.
     */
    flags = arch_irq_save();
    for (uint32_t i = 0U; i < FAIR_TEST_WORKERS; i++) {
        struct task *task;

        ctx->args[i].index = i;
        ctx->args[i].loops = 0U;
        task = task_create_on(0U, fair_worker_entry, &ctx->args[i],
                              i == 1U ? "fair-b" : "fair-a/c");
        if (task == NULL)
            panic("fair: task pool exhausted");
        if (task->sched.class != &sched_class_fair)
            panic("fair: new task %u is not fair", i);
        ctx->workers[i] = task;

        /* A and C are weight 1, B is weight 2. */
        if (!task_set_weight(task, i == 1U ? 2048U : 1024U))
            panic("fair: task_set_weight failed");
        if (task->sched.weight != (i == 1U ? 2048U : 1024U))
            panic("fair: weight was not stored");
        sched_enqueue(task);
    }
    start = atomic_load_acquire_u32(&cpu->timer_ticks);
    arch_irq_restore(flags);

    task_sleep_ticks(FAIR_WINDOW_TICKS);
    end = atomic_load_acquire_u32(&cpu->timer_ticks);
    if (end - start < FAIR_WINDOW_TICKS)
        panic("fair: fixed tick window too short: %u", end - start);

    /* Read the per-task run-time counters consistently under rq_lock. */
    flags = arch_irq_save();
    spin_lock(&cpu->rq_lock);
    a = ctx->workers[0]->sched.runtime_ticks;
    b = ctx->workers[1]->sched.runtime_ticks;
    c = ctx->workers[2]->sched.runtime_ticks;
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);

    if (a == 0U || b == 0U || c == 0U ||
        ctx->args[0].loops == 0U || ctx->args[1].loops == 0U ||
        ctx->args[2].loops == 0U)
        panic("fair: starvation a=%llu b=%llu c=%llu",
              (unsigned long long)a, (unsigned long long)b,
              (unsigned long long)c);

    /*
     * Weights are A:C = 1:1 and B = 2.  Over a 200-tick window a 0.7..1.3
     * band for the equal-weight pair and a 1.7..2.3 band for B/A tolerate
     * tick granularity and the controller's wakeup delay while still
     * rejecting FIFO/equal-weight execution and starvation.
     */
    if (b * 100U < a * 170U || b * 100U > a * 230U)
        panic("fair: weight ratio wrong a=%llu b=%llu",
              (unsigned long long)a, (unsigned long long)b);
    if (c * 100U < a * 70U || c * 100U > a * 130U)
        panic("fair: equal-weight pair skewed a=%llu c=%llu",
              (unsigned long long)a, (unsigned long long)c);

    console_printf("fair: window=%u a=%llu b=%llu c=%llu\n", end - start,
                   (unsigned long long)a, (unsigned long long)b,
                   (unsigned long long)c);
    console_write("TEST PASS: fair-class\n");
    console_write("TEST PASS: fair-weight\n");
    console_write("TEST PASS: fair-no-starve\n");
    console_write("TEST PASS: fair\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

NORETURN void selftest_fair(void)
{
    struct task *controller;

    if (CONFIG_SMP_CPUS != 1U)
        panic("fair selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("fair selftest requires a quiescent setup");

    task_init_boot();
    sched_init(&task_boot);
    timer_start();

    if (task_boot.sched.class != &sched_class_idle)
        panic("fair selftest: boot/idle class is wrong");
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("fair selftest: timer/IF setup is wrong");

    /*
     * With no fair task, the scheduler must fall through to the idle class
     * and keep the current idle task without switching.
     */
    sched_schedule();
    if (sched_current() != &task_boot ||
        task_boot.state != TASK_STATE_RUNNING)
        panic("fair selftest: idle fallback failed");
    console_write("TEST PASS: fair-idle\n");

    controller = task_create(fair_controller_entry, &fair_ctx, "fair-main");
    if (controller == NULL)
        panic("fair selftest: task pool exhausted");
    if (controller->sched.class != &sched_class_fair)
        panic("fair selftest: controller is not fair");
    fair_ctx.controller = controller;
    sched_enqueue(controller);

    sched_schedule();
    cpu_idle_loop();
}
