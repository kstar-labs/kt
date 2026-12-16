#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "delay.h"
#include "lapic.h"
#include "kt/list.h"
#include "panic.h"
#include "platform.h"
#include "kt/preempt.h"
#include "kt/sched.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "trap.h"
#include "kt/types.h"

#define LOCK_TEST_TASKS       2U
#define LOCK_TEST_HOLD_TICKS  5U
#define LOCK_TEST_IRQSAVE_MS  10U

/* IRQ flags 必须保存在调用点，而不是锁对象中。 */
KT_STATIC_ASSERT(sizeof(kt_spinlock_t) == sizeof(uint32_t),
               "spinlock_t must contain only the lock word");
KT_STATIC_ASSERT(offsetof(kt_spinlock_t, lock) == 0,
               "spinlock_t lock word must be the only member");

struct lock_test_ctx {
    volatile uint32_t b_go;
    volatile uint32_t b_runs;
    volatile uint32_t b_irqsave_done;
    volatile uint32_t b_hold_delta;
    volatile uint32_t b_ticks_after_hold;
    volatile uint32_t normal_hold_ticks;
    struct kt_task *a;
    struct kt_task *b;
};

static kt_spinlock_t test_lock = KT_SPINLOCK_INIT;
static struct lock_test_ctx lock_ctx;

static void verify_phase5(struct lock_test_ctx *ctx)
{
    struct kt_cpu *cpu = this_cpu();
    struct host_cpu *hcpu = host_cpu_of(cpu);
    struct kt_task *a = ctx->a;
    struct kt_task *b = ctx->b;

    if (in_irq_context() || hcpu->irq_depth != 0U)
        panic("lock test: completion is in IRQ context");
    if (!kt_preemptible())
        panic("lock test: current task is still non-preemptible");
    if (!arch_irq_enabled())
        panic("lock test: interrupts disabled at completion");
    if (lapic_timer_masked())
        panic("lock test: LAPIC timer became masked");
    if (kt_timer_ticks_of(cpu->cpu_index) <= ctx->b_ticks_after_hold)
        panic("lock test: pending irqsave tick was not delivered");
    if (ctx->normal_hold_ticks < LOCK_TEST_HOLD_TICKS)
        panic("lock test: normal spinlock hold saw too few ticks");
    if (ctx->b_hold_delta != 0U)
        panic("lock test: timer ticked during irqsave hold");
    if (ctx->b_runs == 0U || ctx->b_irqsave_done == 0U)
        panic("lock test: irqsave worker did not finish");
    if (test_lock.lock != 0U)
        panic("lock test: lock object still held");
    if (a->preempt_count != 0U || b->preempt_count != 0U)
        panic("lock test: preempt_count leaked");
    if (cpu->current != a || kt_sched_current() != a)
        panic("lock test: current task mismatch");
    if (a->state != KT_TASK_STATE_RUNNING ||
        kt_list_contains(&cpu->runq, &a->links.run))
        panic("lock test: current task state is wrong");
    if (b->state != KT_TASK_STATE_READY ||
        !kt_list_contains(&cpu->runq, &b->links.run))
        panic("lock test: other task is not queued");
    if (kt_task_boot.state != KT_TASK_STATE_READY ||
        kt_list_contains(&cpu->runq, &kt_task_boot.links.run))
        panic("lock test: boot/idle task state is wrong");
    if (kt_list_count(&cpu->runq) != 1)
        panic("lock test: runq count=%d, expected 1",
              kt_list_count(&cpu->runq));

    if (!kt_task_check_canary(&kt_task_boot))
        panic("lock test: boot/idle stack canary corrupted");
    if (!kt_task_check_canary(a) || !kt_task_check_canary(b))
        panic("lock test: task stack canary corrupted");
}

static void lock_worker_a_entry(void *arg)
{
    struct lock_test_ctx *ctx = arg;
    struct kt_cpu *cpu = this_cpu();
    uint32_t start;
    uint32_t before_b;
    uint32_t elapsed;

    kt_spin_lock(&test_lock);
    if (kt_preemptible())
        panic("lock test: preemptible inside normal spinlock");
    if (!arch_irq_enabled())
        panic("lock test: normal spinlock disabled interrupts");
    if (kt_sched_current() != ctx->a || ctx->a->preempt_count != 1U)
        panic("lock test: normal spinlock did not disable preemption");

    ctx->b_go = 1U;
    before_b = ctx->b_runs;
    start = kt_timer_ticks_of(cpu->cpu_index);
    do {
        elapsed = kt_timer_ticks_of(cpu->cpu_index) - start;
        arch_cpu_relax();
    } while (elapsed < LOCK_TEST_HOLD_TICKS);
    ctx->normal_hold_ticks = elapsed;

    if (ctx->b_runs != before_b)
        panic("lock test: task switched while holding normal spinlock");

    kt_spin_unlock(&test_lock);

    /*
     * 持普通锁期间 timer 置位了 need_resched。spinlock 解锁后必须已经将
     * CPU 交给 B；B 在进入自己的 irqsave 临界区前会增加 b_runs。
     */
    if (ctx->b_runs == 0U)
        panic("lock test: preempt_enable did not schedule after unlock");

    while (ctx->b_irqsave_done == 0U)
        kt_sched_yield();

    verify_phase5(ctx);

    console_printf("lock: hold_ticks=%u b_runs=%u irqsave_delta=%u trap_sched=%u\n",
                   ctx->normal_hold_ticks, ctx->b_runs, ctx->b_hold_delta,
                   host_cpu_of(cpu)->trap_sched_count);
    console_write("TEST PASS: spinlock-normal\n");
    console_write("TEST PASS: spinlock-irqsave\n");
    console_write("TEST PASS: preempt-count\n");
    console_write("TEST PASS: preempt-enable-sched\n");
    console_write("TEST PASS: phase5\n");
    platform_exit(PLATFORM_EXIT_PASS);
}

static void lock_worker_b_entry(void *arg)
{
    struct lock_test_ctx *ctx = arg;

    for (;;) {
        if (ctx->b_go == 0U) {
            kt_sched_yield();
            continue;
        }

        if (ctx->b_irqsave_done == 0U) {
            uint64_t flags;
            uint32_t before;
            uint32_t after;

            ctx->b_runs++;
            kt_spin_lock_irqsave(&test_lock, &flags);
            if (kt_preemptible())
                panic("lock test: preemptible inside irqsave spinlock");
            if (arch_irq_enabled())
                panic("lock test: irqsave spinlock left IF enabled");
            if (kt_sched_current()->preempt_count != 1U)
                panic("lock test: irqsave spinlock preempt_count wrong");

            before = kt_timer_ticks_current();
            arch_delay_ms(LOCK_TEST_IRQSAVE_MS);
            after = kt_timer_ticks_current();
            ctx->b_hold_delta = after - before;
            ctx->b_ticks_after_hold = after;
            ctx->b_irqsave_done = 1U;

            kt_spin_unlock_irqrestore(&test_lock, flags);
            continue;
        }

        /*
         * 这里不要主动让出：irqsave 解锁后，必须由挂起的 timer IRQ 触发
         * 重新调度 A，以证明挂起的 tick 是在 flags 恢复之后才投递的。
         */
        arch_cpu_relax();
    }
}

KT_NORETURN void selftest_phase5(void)
{
    static const char *const names[LOCK_TEST_TASKS] = {
        "lock-a", "lock-b"
    };
    struct kt_task *a;
    struct kt_task *b;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("lock selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("lock selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

    if (lapic_timer_masked())
        panic("lock selftest: timer is masked after start");
    if (arch_irq_enabled())
        panic("lock selftest: timer start enabled interrupts");

    lock_ctx.b_go = 0U;
    lock_ctx.b_runs = 0U;
    lock_ctx.b_irqsave_done = 0U;
    lock_ctx.b_hold_delta = 0U;
    lock_ctx.b_ticks_after_hold = 0U;
    lock_ctx.normal_hold_ticks = 0U;
    lock_ctx.a = NULL;
    lock_ctx.b = NULL;

    a = kt_task_create(lock_worker_a_entry, &lock_ctx, names[0]);
    b = kt_task_create(lock_worker_b_entry, &lock_ctx, names[1]);
    if (a == NULL || b == NULL)
        panic("lock selftest: task pool exhausted");
    lock_ctx.a = a;
    lock_ctx.b = b;

    /*
     * B 先运行，并在等待 b_go 时主动让出；随后 A 运行并获取普通 spinlock。
     * A 解锁时，B 就是队列中的下一个任务。
     */
    kt_sched_enqueue(b);
    kt_sched_enqueue(a);

    kt_sched_schedule();
    panic("lock selftest: control returned to idle without workers");
}
