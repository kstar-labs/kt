#include "selftest.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/switch.h"
#include "console.h"
#include "cpu.h"
#include "panic.h"
#include "kt/task.h"
#include "kt/types.h"

#define TASK_SWITCH_ROUNDS 20U
#define TASK_A_PATTERN     0xA5A5A5A5A5A5A5A5ULL
#define TASK_B_PATTERN     0x5A5A5A5A5A5A5A5AULL

struct switch_test_ctx {
    struct kt_task *boot;
    struct kt_task *a;
    struct kt_task *b;
    uint32_t switches;
    uint32_t callee_checks;
};

static struct switch_test_ctx test_ctx;

static void switch_task_body(struct switch_test_ctx *ctx,
                             struct kt_task *self, struct kt_task *other,
                             uint64_t pattern)
{
    for (;;) {
        uint64_t bad = arch_test_callee_saved(self, other, pattern);

        if (bad != 0U)
            panic("task %u: callee-saved check failed mask=0x%lx",
                  self->id, bad);

        ctx->callee_checks++;
        ctx->switches++;
        if (ctx->switches >= TASK_SWITCH_ROUNDS)
            kt_task_switch(self, ctx->boot);
    }
}

static void task_a_entry(void *arg)
{
    struct switch_test_ctx *ctx = arg;

    /* 保持阶段 2 手工切换的约定（IF=0）。 */
    arch_irq_disable();
    switch_task_body(ctx, ctx->a, ctx->b, TASK_A_PATTERN);
}

static void task_b_entry(void *arg)
{
    struct switch_test_ctx *ctx = arg;

    /* 保持阶段 2 手工切换的约定（IF=0）。 */
    arch_irq_disable();
    switch_task_body(ctx, ctx->b, ctx->a, TASK_B_PATTERN);
}

void selftest_phase2(void)
{
    struct kt_task *a;
    struct kt_task *b;

    if (KT_CONFIG_SMP_CPUS != 1U)
        panic("task-switch selftest requires SMP=1");

    if (arch_irq_enabled())
        panic("task-switch selftest requires interrupts disabled");

    kt_task_init_boot();

    test_ctx.boot = &kt_task_boot;
    test_ctx.a = NULL;
    test_ctx.b = NULL;
    test_ctx.switches = 0U;
    test_ctx.callee_checks = 0U;

    a = kt_task_create(task_a_entry, &test_ctx, "task-a");
    b = kt_task_create(task_b_entry, &test_ctx, "task-b");
    if (a == NULL || b == NULL)
        panic("task pool exhausted");

    test_ctx.a = a;
    test_ctx.b = b;

    kt_task_switch(&kt_task_boot, a);

    if (arch_irq_enabled())
        panic("task switch enabled interrupts");

    if (test_ctx.switches != TASK_SWITCH_ROUNDS ||
        test_ctx.callee_checks != TASK_SWITCH_ROUNDS)
        panic("task switch rounds incomplete: switches=%u checks=%u",
              test_ctx.switches, test_ctx.callee_checks);

    if (kt_task_boot.state != KT_TASK_STATE_RUNNING)
        panic("boot task is not RUNNING after switch-back");
    if (a->state != KT_TASK_STATE_READY || b->state != KT_TASK_STATE_READY)
        panic("task states are not READY after switch-back");

    if (!kt_task_check_canary(&kt_task_boot))
        panic("boot stack canary corrupted");
    if (!kt_task_check_canary(a))
        panic("task-a stack canary corrupted");
    if (!kt_task_check_canary(b))
        panic("task-b stack canary corrupted");

    console_printf("task: switches=%u callee_checks=%u\n",
                   test_ctx.switches, test_ctx.callee_checks);
    console_write("TEST PASS: callee-saved\n");
    console_write("TEST PASS: stack-canary\n");
    console_write("TEST PASS: task-switch\n");
}
