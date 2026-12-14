#include "task.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/switch.h"
#include "panic.h"
#include "types.h"

#define TASK_STACK_SIZE 16384U
#define MAX_TASKS       8U
#define TASK_STACK_CANARY 0x5A5A5A5A5A5A5A5AULL

_Static_assert(offsetof(struct task, sp) == 0,
               "arch_context_switch stores prev->sp at offset 0");
_Static_assert((TASK_STACK_SIZE % 16U) == 0,
               "task stacks must be 16-byte aligned at the top");

extern uint8_t boot_stack_bottom[];
extern uint8_t boot_stack_top[];

struct task task_boot;

static struct task task_pool[MAX_TASKS];
static uint8_t task_stacks[MAX_TASKS][TASK_STACK_SIZE] ALIGNED(16);
static uint32_t next_task_id = 1U;

static void task_write_canary(struct task *task)
{
    *(volatile uint64_t *)(uintptr_t)task->stack_low = TASK_STACK_CANARY;
}

void task_init_boot(void)
{
    task_boot.sp = 0U;
    task_boot.stack_low = (uintptr_t)boot_stack_bottom;
    task_boot.stack_high = (uintptr_t)boot_stack_top;
    task_boot.state = TASK_STATE_RUNNING;
    task_boot.preempt_count = 0U;
    list_node_init(&task_boot.run_node);
    task_boot.entry = NULL;
    task_boot.arg = NULL;
    task_boot.id = 0U;
    task_boot.name = "boot";
    task_write_canary(&task_boot);
}

struct task *task_create(void (*entry)(void *), void *arg, const char *name)
{
    struct task *task = NULL;

    if (entry == NULL)
        panic("task_create: null entry");

    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        if (task_pool[i].state == TASK_STATE_NEW) {
            task = &task_pool[i];
            break;
        }
    }
    if (task == NULL)
        return NULL;

    task->stack_low = (uintptr_t)&task_stacks[task - task_pool][0];
    task->stack_high = task->stack_low + TASK_STACK_SIZE;
    task->entry = entry;
    task->arg = arg;
    task->id = next_task_id++;
    task->name = name != NULL ? name : "task";
    task->state = TASK_STATE_NEW;
    task->preempt_count = 0U;
    list_node_init(&task->run_node);

    task_write_canary(task);
    arch_task_init_context(task);
    task->state = TASK_STATE_READY;
    return task;
}

/*
 * Called by the arch trampoline on a new task's first run.  The task is
 * already TASK_STATE_RUNNING (the switching path set it before switching
 * here).
 */
NORETURN void task_bootstrap(struct task *task)
{
    if (task == NULL || task->entry == NULL)
        panic("task_bootstrap: invalid task");

    if (task->state != TASK_STATE_RUNNING)
        panic("task_bootstrap: task %u is not RUNNING", task->id);

    /*
     * Phase 4: new kernel tasks start preemptible.  Stage 2/3 selftest
     * tasks that need the old IF=0 switch contract disable interrupts at
     * their entry immediately.
     */
    arch_irq_enable();
    task->entry(task->arg);
    panic("task %u entry returned", task->id);
}

void task_switch_raw(struct task *prev, struct task *next)
{
    if (prev == NULL || next == NULL)
        panic("task_switch_raw: null task");
    if (prev == next)
        panic("task_switch_raw: prev == next");
    if (arch_irq_enabled())
        panic("task_switch_raw: interrupts must be disabled");

    arch_context_switch(prev, next);
}

void task_switch(struct task *prev, struct task *next)
{
    if (prev == NULL || next == NULL)
        panic("task_switch: null task");
    if (prev == next)
        panic("task_switch: prev == next");
    if (arch_irq_enabled())
        panic("task_switch: interrupts must be disabled");
    if (prev->state != TASK_STATE_RUNNING)
        panic("task_switch: prev task %u is not RUNNING", prev->id);
    if (next->state != TASK_STATE_READY)
        panic("task_switch: next task %u is not READY", next->id);
    if (next->sp == 0U)
        panic("task_switch: next task %u has no saved SP", next->id);

    prev->state = TASK_STATE_READY;
    next->state = TASK_STATE_RUNNING;
    task_switch_raw(prev, next);
}

bool task_check_canary(const struct task *task)
{
    if (task == NULL || task->stack_low == 0U)
        return false;

    return *(const volatile uint64_t *)(uintptr_t)task->stack_low ==
           TASK_STACK_CANARY;
}
