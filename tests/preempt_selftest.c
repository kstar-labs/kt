#include "selftest.h"

#include "kt/atomic.h"
#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "kt/list.h"
#include "panic.h"
#include "platform.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "trap.h"
#include "kt/types.h"

#define PREEMPT_TEST_TASKS 2U
#define PREEMPT_LINE_TICKS 10U

/*
 * 长度足以让 1 kHz timer 打断一次未加同步的写入。
 * 测试框架会检查每一行在串口日志中完整出现。
 */
#define PREEMPT_CONSOLE_DIGITS 2048U
#define PREEMPT_CONSOLE_BUF    (10U + PREEMPT_CONSOLE_DIGITS + 8U)

struct preempt_test_ctx {
    volatile uint32_t loops[PREEMPT_TEST_TASKS];
    volatile uint32_t printed[PREEMPT_TEST_TASKS];
    volatile uint32_t done;
    struct kt_task *tasks[PREEMPT_TEST_TASKS];
};

struct preempt_worker_arg {
    struct preempt_test_ctx *ctx;
    uint32_t index;
    struct kt_task *task;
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
    struct kt_cpu *cpu = this_cpu();
    struct host_cpu *hcpu = host_cpu_of(cpu);
    struct kt_task *other = ctx->tasks[1U - worker->index];
    struct kt_task *current = worker->task;

    if (in_irq_context() || hcpu->irq_depth != 0U)
        panic("preempt test: completion is in IRQ context");
    if (lapic_timer_masked())
        panic("preempt test: LAPIC timer became masked");
    if (kt_timer_ticks_of(cpu->cpu_index) < PREEMPT_LINE_TICKS)
        panic("preempt test: timer did not tick enough");
    if (hcpu->trap_sched_count == 0U)
        panic("preempt test: no schedule from trap return");
    if (ctx->loops[0] == 0U || ctx->loops[1] == 0U)
        panic("preempt test: a worker never ran");
    if (ctx->printed[0] == 0U || ctx->printed[1] == 0U)
        panic("preempt test: a console line was not emitted");

    if (cpu->current != current || kt_sched_current() != current)
        panic("preempt test: current task mismatch");
    if (cpu->idle_task != &kt_task_boot)
        panic("preempt test: idle task pointer changed");
    if (current->state != KT_TASK_STATE_RUNNING ||
        kt_list_contains(&cpu->runq, &current->links.run))
        panic("preempt test: current worker state is wrong");
    if (other == NULL || other->state != KT_TASK_STATE_READY ||
        !kt_list_contains(&cpu->runq, &other->links.run))
        panic("preempt test: other worker is not queued");
    if (kt_task_boot.state != KT_TASK_STATE_READY ||
        kt_list_contains(&cpu->runq, &kt_task_boot.links.run))
        panic("preempt test: boot/idle task state is wrong");
    if (kt_list_count(&cpu->runq) != 1)
        panic("preempt test: runq count=%d, expected 1",
              kt_list_count(&cpu->runq));

    if (!kt_task_check_canary(&kt_task_boot))
        panic("preempt test: boot/idle stack canary corrupted");
    for (uint32_t i = 0U; i < PREEMPT_TEST_TASKS; i++) {
        if (ctx->tasks[i] == NULL || !kt_task_check_canary(ctx->tasks[i]))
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
            kt_timer_ticks_current() >=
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
                               kt_timer_ticks_current(), ctx->loops[0],
                               ctx->loops[1], host_this_cpu()->trap_sched_count);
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

KT_NORETURN void selftest_phase4(void)
{
    static const char *const names[PREEMPT_TEST_TASKS] = {
        "preempt-0", "preempt-1"
    };
    uint32_t i;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("preempt selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("preempt selftest requires a quiescent setup");

    kt_task_init_boot();
    kt_sched_init(&kt_task_boot);
    kt_timer_start();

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
        struct kt_task *task = kt_task_create(preempt_worker_entry,
                                        &preempt_args[i], names[i]);

        if (task == NULL)
            panic("preempt selftest: task pool exhausted");
        preempt_ctx.tasks[i] = task;
        preempt_args[i].task = task;
        kt_sched_enqueue(task);
    }

    if (kt_list_count(&this_cpu()->runq) != PREEMPT_TEST_TASKS)
        panic("preempt selftest: run queue has %d tasks, expected %u",
              kt_list_count(&this_cpu()->runq), PREEMPT_TEST_TASKS);

    /*
     * boot/idle 任务切换到第一个可抢占的 worker；worker 从不主动让出，
     * 只有在 timer 抢占发生后才会结束。
     */
    kt_sched_schedule();
    panic("preempt selftest: control returned to idle without workers");
}
