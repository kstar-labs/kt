#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "delay.h"
#include "lapic.h"
#include "list.h"
#include "panic.h"
#include "platform.h"
#include "preempt.h"
#include "sched.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"
#include "trap.h"
#include "types.h"

#define LOCK_TEST_TASKS       2U
#define LOCK_TEST_HOLD_TICKS  5U
#define LOCK_TEST_IRQSAVE_MS  10U

/* IRQ flags must live at the call site, not in the lock object. */
_Static_assert(sizeof(spinlock_t) == sizeof(uint32_t),
               "spinlock_t must contain only the lock word");
_Static_assert(offsetof(spinlock_t, lock) == 0,
               "spinlock_t lock word must be the only member");

struct lock_test_ctx {
    volatile uint32_t b_go;
    volatile uint32_t b_runs;
    volatile uint32_t b_irqsave_done;
    volatile uint32_t b_hold_delta;
    volatile uint32_t b_ticks_after_hold;
    volatile uint32_t normal_hold_ticks;
    struct task *a;
    struct task *b;
};

static spinlock_t test_lock = SPINLOCK_INIT;
static struct lock_test_ctx lock_ctx;

static void verify_phase5(struct lock_test_ctx *ctx)
{
    struct cpu *cpu = this_cpu();
    struct task *a = ctx->a;
    struct task *b = ctx->b;

    if (in_irq_context() || cpu->irq_depth != 0U)
        panic("lock test: completion is in IRQ context");
    if (!preemptible())
        panic("lock test: current task is still non-preemptible");
    if (!arch_irq_enabled())
        panic("lock test: interrupts disabled at completion");
    if (lapic_timer_masked())
        panic("lock test: LAPIC timer became masked");
    if (atomic_load_acquire_u32(&cpu->timer_ticks) <= ctx->b_ticks_after_hold)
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
    if (cpu->current != a || sched_current() != a)
        panic("lock test: current task mismatch");
    if (a->state != TASK_STATE_RUNNING ||
        list_contains(&cpu->runq, &a->links.run))
        panic("lock test: current task state is wrong");
    if (b->state != TASK_STATE_READY ||
        !list_contains(&cpu->runq, &b->links.run))
        panic("lock test: other task is not queued");
    if (task_boot.state != TASK_STATE_READY ||
        list_contains(&cpu->runq, &task_boot.links.run))
        panic("lock test: boot/idle task state is wrong");
    if (list_count(&cpu->runq) != 1)
        panic("lock test: runq count=%d, expected 1",
              list_count(&cpu->runq));

    if (!task_check_canary(&task_boot))
        panic("lock test: boot/idle stack canary corrupted");
    if (!task_check_canary(a) || !task_check_canary(b))
        panic("lock test: task stack canary corrupted");
}

static void lock_worker_a_entry(void *arg)
{
    struct lock_test_ctx *ctx = arg;
    struct cpu *cpu = this_cpu();
    uint32_t start;
    uint32_t before_b;
    uint32_t elapsed;

    spin_lock(&test_lock);
    if (preemptible())
        panic("lock test: preemptible inside normal spinlock");
    if (!arch_irq_enabled())
        panic("lock test: normal spinlock disabled interrupts");
    if (sched_current() != ctx->a || ctx->a->preempt_count != 1U)
        panic("lock test: normal spinlock did not disable preemption");

    ctx->b_go = 1U;
    before_b = ctx->b_runs;
    start = atomic_load_acquire_u32(&cpu->timer_ticks);
    do {
        elapsed = atomic_load_acquire_u32(&cpu->timer_ticks) - start;
        arch_cpu_relax();
    } while (elapsed < LOCK_TEST_HOLD_TICKS);
    ctx->normal_hold_ticks = elapsed;

    if (ctx->b_runs != before_b)
        panic("lock test: task switched while holding normal spinlock");

    spin_unlock(&test_lock);

    /*
     * The timer set need_resched while we held the normal lock.  The spinlock
     * unlock must have handed the CPU to B; B increments b_runs before it
     * enters its irqsave section.
     */
    if (ctx->b_runs == 0U)
        panic("lock test: preempt_enable did not schedule after unlock");

    while (ctx->b_irqsave_done == 0U)
        sched_yield();

    verify_phase5(ctx);

    console_printf("lock: hold_ticks=%u b_runs=%u irqsave_delta=%u trap_sched=%u\n",
                   ctx->normal_hold_ticks, ctx->b_runs, ctx->b_hold_delta,
                   cpu->trap_sched_count);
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
            sched_yield();
            continue;
        }

        if (ctx->b_irqsave_done == 0U) {
            uint64_t flags;
            uint32_t before;
            uint32_t after;

            ctx->b_runs++;
            spin_lock_irqsave(&test_lock, &flags);
            if (preemptible())
                panic("lock test: preemptible inside irqsave spinlock");
            if (arch_irq_enabled())
                panic("lock test: irqsave spinlock left IF enabled");
            if (sched_current()->preempt_count != 1U)
                panic("lock test: irqsave spinlock preempt_count wrong");

            before = atomic_load_acquire_u32(&this_cpu()->timer_ticks);
            arch_delay_ms(LOCK_TEST_IRQSAVE_MS);
            after = atomic_load_acquire_u32(&this_cpu()->timer_ticks);
            ctx->b_hold_delta = after - before;
            ctx->b_ticks_after_hold = after;
            ctx->b_irqsave_done = 1U;

            spin_unlock_irqrestore(&test_lock, flags);
            continue;
        }

        /*
         * Do not yield here: after irqsave unlock the pending timer IRQ must
         * be the event that schedules A again, proving the pending tick was
         * delivered after flags restoration.
         */
        arch_cpu_relax();
    }
}

NORETURN void selftest_phase5(void)
{
    static const char *const names[LOCK_TEST_TASKS] = {
        "lock-a", "lock-b"
    };
    struct task *a;
    struct task *b;

    if (CONFIG_SMP_CPUS != 1U)
        panic("lock selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("lock selftest requires a quiescent setup");

    task_init_boot();
    sched_init(&task_boot);
    timer_start();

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

    a = task_create(lock_worker_a_entry, &lock_ctx, names[0]);
    b = task_create(lock_worker_b_entry, &lock_ctx, names[1]);
    if (a == NULL || b == NULL)
        panic("lock selftest: task pool exhausted");
    lock_ctx.a = a;
    lock_ctx.b = b;

    /*
     * B runs first and yields while waiting for b_go; A then runs and takes
     * the normal spinlock.  When A unlocks, B is the next queued task.
     */
    sched_enqueue(b);
    sched_enqueue(a);

    sched_schedule();
    panic("lock selftest: control returned to idle without workers");
}
