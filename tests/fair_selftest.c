#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"

#define FAIR_TEST_WORKERS 3U
#define FAIR_WINDOW_TICKS 200U

struct fair_worker_arg {
    uint32_t index;
    volatile uint64_t loops;
};

struct fair_test_ctx {
    struct kt_task *controller;
    struct kt_task *workers[FAIR_TEST_WORKERS];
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
    struct kt_cpu *cpu = this_cpu();
    struct kt_task *cur = kt_sched_current();
    uint64_t flags;
    uint32_t start;
    uint32_t end;
    uint64_t a;
    uint64_t b;
    uint64_t c;

    if (cpu->cpu_index != 0U || cur != ctx->controller)
        panic("fair: controller is on the wrong cpu/task");
    if (cur->sched.class != &kt_sched_class_fair)
        panic("fair: controller is not in the fair class");
    if (kt_task_boot.sched.class != &kt_sched_class_idle)
        panic("fair: idle task is not in the idle class");

    /*
     * 在中间不产生 tick 的情况下入队全部 worker，使它们首次运行时的计数
     * 与测量窗口从同一时间点开始。
     */
    flags = arch_irq_save();
    for (uint32_t i = 0U; i < FAIR_TEST_WORKERS; i++) {
        struct kt_task *task;

        ctx->args[i].index = i;
        ctx->args[i].loops = 0U;
        task = kt_task_create_on(0U, fair_worker_entry, &ctx->args[i],
                              i == 1U ? "fair-b" : "fair-a/c");
        if (task == NULL)
            panic("fair: task pool exhausted");
        if (task->sched.class != &kt_sched_class_fair)
            panic("fair: new task %u is not fair", i);
        ctx->workers[i] = task;

        /* A 和 C 的权重为 1，B 的权重为 2。 */
        if (!kt_task_set_weight(task, i == 1U ? 2048U : 1024U))
            panic("fair: task_set_weight failed");
        if (task->sched.weight != (i == 1U ? 2048U : 1024U))
            panic("fair: weight was not stored");
        kt_sched_enqueue(task);
    }
    start = kt_timer_ticks_of(cpu->cpu_index);
    arch_irq_restore(flags);

    kt_task_sleep_ticks(FAIR_WINDOW_TICKS);
    end = kt_timer_ticks_of(cpu->cpu_index);
    if (end - start < FAIR_WINDOW_TICKS)
        panic("fair: fixed tick window too short: %u", end - start);

    /* 在 rq_lock 下读取各任务的运行时间计数，保证快照一致。 */
    flags = arch_irq_save();
    kt_spin_lock(&cpu->rq_lock);
    a = ctx->workers[0]->sched.runtime_ticks;
    b = ctx->workers[1]->sched.runtime_ticks;
    c = ctx->workers[2]->sched.runtime_ticks;
    kt_spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);

    if (a == 0U || b == 0U || c == 0U ||
        ctx->args[0].loops == 0U || ctx->args[1].loops == 0U ||
        ctx->args[2].loops == 0U)
        panic("fair: starvation a=%llu b=%llu c=%llu",
              (unsigned long long)a, (unsigned long long)b,
              (unsigned long long)c);

    /*
     * A 与 C 权重相等，B 的权重是它们的两倍。在 200 tick 的窗口内，等权
     * 任务对的比值采用 0.7..1.3 的区间、B/A 采用 1.7..2.3 的区间，
     * 以容忍 tick 粒度和控制任务的唤醒延迟，同时仍能排除 FIFO/等权执行
     * 与饥饿。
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

KT_NORETURN void selftest_fair(void)
{
    struct kt_task *controller;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("fair selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("fair selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    if (kt_task_boot.sched.class != &kt_sched_class_idle)
        panic("fair selftest: boot/idle class is wrong");
    if (arch_irq_enabled() || lapic_timer_masked())
        panic("fair selftest: timer/IF setup is wrong");

    /*
     * 没有 fair 任务时，调度器必须回退到 idle 类，并保持当前 idle 任务
     * 不变，不进行切换。
     */
    kt_sched_schedule();
    if (kt_sched_current() != &kt_task_boot ||
        kt_task_boot.state != KT_TASK_STATE_RUNNING)
        panic("fair selftest: idle fallback failed");
    console_write("TEST PASS: fair-idle\n");

    controller = kt_task_create(fair_controller_entry, &fair_ctx, "fair-main");
    if (controller == NULL)
        panic("fair selftest: task pool exhausted");
    if (controller->sched.class != &kt_sched_class_fair)
        panic("fair selftest: controller is not fair");
    fair_ctx.controller = controller;
    kt_sched_enqueue(controller);

    kt_sched_schedule();
    cpu_idle_loop();
}
