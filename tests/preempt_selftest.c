#include "selftest.h"

#include "atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "list.h"
#include "panic.h"
#include "platform.h"
#include "sched.h"
#include "task.h"
#include "timer.h"
#include "trap.h"
#include "types.h"

#define PREEMPT_TEST_TASKS 2U
#define PREEMPT_LINE_TICKS 10U

/*
 * Long enough that a 1 kHz timer would interrupt an unsynchronized write.
 * The harness checks that each line appears intact in the serial log.
 */
#define PREEMPT_CONSOLE_DIGITS 2048U
#define PREEMPT_CONSOLE_BUF    (10U + PREEMPT_CONSOLE_DIGITS + 8U)

struct preempt_test_ctx {
    volatile uint32_t loops[PREEMPT_TEST_TASKS];
    volatile uint32_t printed[PREEMPT_TEST_TASKS];
    volatile uint32_t done;
    struct task *tasks[PREEMPT_TEST_TASKS];
};

struct preempt_worker_arg {
    struct preempt_test_ctx *ctx;
    uint32_t index;
    struct task *task;
    const char *console_line;
};

static struct preempt_test_ctx preempt_ctx;
static struct preempt_worker_arg preempt_args[PREEMPT_TEST_TASKS];
static char preempt_console_lines[PREEMPT_TEST_TASKS][PREEMPT_CONSOLE_BUF];

static void build_console_line(char *buf, char tag)
{
    char *p = buf;

    *p++ = 'C';
    *p++ = 'O';
    *p++ = 'N';
    *p++ = 'S';
    *p++ = 'O';
    *p++ = 'L';
    *p++ = 'E';
    *p++ = '-';
    *p++ = tag;
    *p++ = '-';
    for (uint32_t i = 0U; i < PREEMPT_CONSOLE_DIGITS; i++)
        *p++ = (char)('0' + (i % 10U));
    *p++ = '-';
    *p++ = 'E';
    *p++ = 'N';
    *p++ = 'D';
    *p++ = '\n';
    *p = '\0';
}

static void verify_preemption(struct preempt_worker_arg *worker)
{
    struct preempt_test_ctx *ctx = worker->ctx;
    struct cpu *cpu = this_cpu();
    struct task *other = ctx->tasks[1U - worker->index];
    struct task *current = worker->task;

    if (in_irq_context() || cpu->irq_depth != 0U)
        panic("preempt test: completion is in IRQ context");
    if (lapic_timer_masked())
        panic("preempt test: LAPIC timer became masked");
    if (atomic_load_acquire_u32(&cpu->timer_ticks) < PREEMPT_LINE_TICKS)
        panic("preempt test: timer did not tick enough");
    if (cpu->trap_sched_count == 0U)
        panic("preempt test: no schedule from trap return");
    if (ctx->loops[0] == 0U || ctx->loops[1] == 0U)
        panic("preempt test: a worker never ran");
    if (ctx->printed[0] == 0U || ctx->printed[1] == 0U)
        panic("preempt test: a console line was not emitted");

    if (cpu->current != current || sched_current() != current)
        panic("preempt test: current task mismatch");
    if (cpu->idle_task != &task_boot)
        panic("preempt test: idle task pointer changed");
    if (current->state != TASK_STATE_RUNNING ||
        list_contains(&cpu->runq, &current->links.run))
        panic("preempt test: current worker state is wrong");
    if (other == NULL || other->state != TASK_STATE_READY ||
        !list_contains(&cpu->runq, &other->links.run))
        panic("preempt test: other worker is not queued");
    if (task_boot.state != TASK_STATE_READY ||
        list_contains(&cpu->runq, &task_boot.links.run))
        panic("preempt test: boot/idle task state is wrong");
    if (list_count(&cpu->runq) != 1)
        panic("preempt test: runq count=%d, expected 1",
              list_count(&cpu->runq));

    if (!task_check_canary(&task_boot))
        panic("preempt test: boot/idle stack canary corrupted");
    for (uint32_t i = 0U; i < PREEMPT_TEST_TASKS; i++) {
        if (ctx->tasks[i] == NULL || !task_check_canary(ctx->tasks[i]))
            panic("preempt test: worker %u stack canary corrupted", i);
    }
}

static void preempt_worker_entry(void *arg)
{
    struct preempt_worker_arg *worker = arg;
    struct preempt_test_ctx *ctx = worker->ctx;

    for (;;) {
        ctx->loops[worker->index]++;

        if (ctx->printed[worker->index] == 0U &&
            atomic_load_acquire_u32(&this_cpu()->timer_ticks) >=
                PREEMPT_LINE_TICKS) {
            console_write(worker->console_line);
            ctx->printed[worker->index] = 1U;
        }

        if (ctx->printed[0] != 0U && ctx->printed[1] != 0U) {
            arch_irq_disable();
            if (ctx->done == 0U) {
                ctx->done = 1U;
                verify_preemption(worker);
                console_printf("preempt: ticks=%u loops=%u/%u trap_sched=%u\n",
                               this_cpu()->timer_ticks, ctx->loops[0],
                               ctx->loops[1], this_cpu()->trap_sched_count);
                console_write("TEST PASS: timer-irq\n");
                console_write("TEST PASS: preempt-no-yield\n");
                console_write("TEST PASS: trap-return-sched\n");
                console_write("TEST PASS: console-lock\n");
                console_write("TEST PASS: phase4\n");
                platform_exit(PLATFORM_EXIT_PASS);
            }
            arch_irq_enable();
        }
    }
}

NORETURN void selftest_phase4(void)
{
    static const char *const names[PREEMPT_TEST_TASKS] = {
        "preempt-0", "preempt-1"
    };
    uint32_t i;

    if (CONFIG_SMP_CPUS != 1U)
        panic("preempt selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("preempt selftest requires a quiescent setup");

    task_init_boot();
    sched_init(&task_boot);
    timer_start();

    if (lapic_timer_masked())
        panic("preempt selftest: timer is masked after start");
    if (arch_irq_enabled())
        panic("preempt selftest: timer start enabled interrupts");

    build_console_line(preempt_console_lines[0], 'A');
    build_console_line(preempt_console_lines[1], 'B');

    preempt_ctx.done = 0U;
    for (i = 0U; i < PREEMPT_TEST_TASKS; i++) {
        preempt_ctx.loops[i] = 0U;
        preempt_ctx.printed[i] = 0U;
        preempt_ctx.tasks[i] = NULL;
        preempt_args[i].ctx = &preempt_ctx;
        preempt_args[i].index = i;
        preempt_args[i].task = NULL;
        preempt_args[i].console_line = preempt_console_lines[i];
    }

    console_write("preempt: timer started\n");

    for (i = 0U; i < PREEMPT_TEST_TASKS; i++) {
        struct task *task = task_create(preempt_worker_entry,
                                        &preempt_args[i], names[i]);

        if (task == NULL)
            panic("preempt selftest: task pool exhausted");
        preempt_ctx.tasks[i] = task;
        preempt_args[i].task = task;
        sched_enqueue(task);
    }

    if (list_count(&this_cpu()->runq) != PREEMPT_TEST_TASKS)
        panic("preempt selftest: run queue has %d tasks, expected %u",
              list_count(&this_cpu()->runq), PREEMPT_TEST_TASKS);

    /*
     * The boot/idle task switches to the first preemptible worker; the
     * workers never yield and finish only after timer preemption.
     */
    sched_schedule();
    panic("preempt selftest: control returned to idle without workers");
}
