#include "selftest.h"

#include "console.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "platform.h"
#include "sched.h"
#include "task.h"
#include "types.h"

#define SCHED_TEST_TASKS  4U
#define SCHED_TEST_ROUNDS 5U
#define SCHED_TEST_TOTAL  (SCHED_TEST_TASKS * SCHED_TEST_ROUNDS)

struct sched_test_ctx {
    struct task *workers[SCHED_TEST_TASKS];
    uint32_t runs[SCHED_TEST_TASKS];
    uint32_t total;
};

struct sched_worker_arg {
    struct sched_test_ctx *test;
    uint32_t index;
    struct task *task;
};

static struct sched_test_ctx sched_ctx;
static struct sched_worker_arg sched_args[SCHED_TEST_TASKS];

static void verify_round_robin(struct sched_worker_arg *worker)
{
    struct sched_test_ctx *ctx = worker->test;
    struct cpu *cpu = this_cpu();
    struct task *task;
    uint32_t i;
    uint32_t queued = 0U;

    if (arch_irq_enabled())
        panic("sched test: interrupts enabled at completion");
    if (!lapic_timer_masked())
        panic("sched test: LAPIC timer became unmasked");
    if (cpu->current != worker->task || sched_current() != worker->task)
        panic("sched test: current task mismatch");
    if (cpu->idle_task != &task_boot)
        panic("sched test: idle task pointer changed");
    if (task_boot.state != TASK_STATE_READY || task_boot.on_rq)
        panic("sched test: boot/idle task state is wrong");
    if (cpu->runq_len != SCHED_TEST_TASKS - 1U)
        panic("sched test: runq_len=%u, expected %u",
              cpu->runq_len, SCHED_TEST_TASKS - 1U);
    if (ctx->total != SCHED_TEST_TOTAL)
        panic("sched test: total=%u, expected %u",
              ctx->total, SCHED_TEST_TOTAL);

    if (!task_check_canary(&task_boot))
        panic("sched test: boot/idle stack canary corrupted");

    for (i = 0U; i < SCHED_TEST_TASKS; i++) {
        task = ctx->workers[i];
        if (task == NULL)
            panic("sched test: worker %u is missing", i);
        if (ctx->runs[i] != SCHED_TEST_ROUNDS)
            panic("sched test: worker %u ran %u times, expected %u",
                  i, ctx->runs[i], SCHED_TEST_ROUNDS);
        if (task == worker->task) {
            if (task->state != TASK_STATE_RUNNING || task->on_rq)
                panic("sched test: current worker %u state is wrong", i);
        } else {
            if (task->state != TASK_STATE_READY || !task->on_rq)
                panic("sched test: worker %u is not queued", i);
        }
        if (!task_check_canary(task))
            panic("sched test: worker %u stack canary corrupted", i);
    }

    for (task = cpu->runq_head; task != NULL; task = task->rq_next) {
        queued++;
        if (queued > SCHED_TEST_TASKS)
            panic("sched test: run queue is cyclic or too long");
        if (task == worker->task || task == &task_boot)
            panic("sched test: current/idle task is on the run queue");
        if (task->state != TASK_STATE_READY || !task->on_rq)
            panic("sched test: queued task %u has a bad state", task->id);
    }
    if (queued != SCHED_TEST_TASKS - 1U)
        panic("sched test: run queue has %u tasks, expected %u",
              queued, SCHED_TEST_TASKS - 1U);
}

static void sched_worker_entry(void *arg)
{
    struct sched_worker_arg *worker = arg;
    struct sched_test_ctx *ctx = worker->test;

    for (;;) {
        ctx->runs[worker->index]++;
        ctx->total++;

        if (ctx->total == SCHED_TEST_TOTAL) {
            verify_round_robin(worker);
            console_printf("sched: tasks=%u rounds=%u\n",
                           SCHED_TEST_TASKS, SCHED_TEST_ROUNDS);
            console_write("TEST PASS: sched-no-timer\n");
            console_write("TEST PASS: sched-round-robin\n");
            console_write("TEST PASS: sched\n");
            platform_exit(PLATFORM_EXIT_PASS);
        }

        sched_yield();
    }
}

NORETURN void selftest_phase3(void)
{
    static const char *const names[SCHED_TEST_TASKS] = {
        "worker-0", "worker-1", "worker-2", "worker-3"
    };
    uint32_t i;

    if (CONFIG_SMP_CPUS != 1U)
        panic("sched selftest requires SMP=1");
    if (arch_irq_enabled())
        panic("sched selftest requires interrupts disabled");
    if (!lapic_timer_masked())
        panic("sched selftest: LAPIC timer must be masked");

    task_init_boot();
    sched_init(&task_boot);

    if (sched_current() != &task_boot || this_cpu()->idle_task != &task_boot)
        panic("sched selftest: boot task is not current/idle");
    if (this_cpu()->runq_head != NULL || this_cpu()->runq_tail != NULL ||
        this_cpu()->runq_len != 0U)
        panic("sched selftest: run queue is not empty");

    /*
     * No runnable task exists: the scheduler must keep the idle task as
     * current and return without a context switch.
     */
    sched_schedule();
    if (sched_current() != &task_boot)
        panic("sched selftest: scheduler left idle with an empty queue");
    if (task_boot.state != TASK_STATE_RUNNING)
        panic("sched selftest: idle task is not RUNNING");
    if (arch_irq_enabled())
        panic("sched selftest: scheduler enabled interrupts");

    console_write("TEST PASS: sched-idle\n");

    sched_ctx.total = 0U;
    for (i = 0U; i < SCHED_TEST_TASKS; i++) {
        sched_ctx.workers[i] = NULL;
        sched_ctx.runs[i] = 0U;
        sched_args[i].test = &sched_ctx;
        sched_args[i].index = i;
        sched_args[i].task = NULL;
    }

    for (i = 0U; i < SCHED_TEST_TASKS; i++) {
        struct task *task = task_create(sched_worker_entry, &sched_args[i],
                                        names[i]);

        if (task == NULL)
            panic("sched selftest: task pool exhausted");
        sched_ctx.workers[i] = task;
        sched_args[i].task = task;
        sched_enqueue(task);
    }

    if (this_cpu()->runq_len != SCHED_TEST_TASKS)
        panic("sched selftest: run queue has %u tasks, expected %u",
              this_cpu()->runq_len, SCHED_TEST_TASKS);
    if (arch_irq_enabled())
        panic("sched selftest: enqueue enabled interrupts");

    /*
     * The boot/idle task is current.  Scheduling away must start worker-0;
     * the workers finish the test and exit QEMU from task context.
     */
    sched_schedule();
    panic("sched selftest: control returned to idle without workers");
}
