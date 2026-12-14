#include "sched.h"

#include "atomic.h"
#include "cpu.h"
#include "panic.h"
#include "task.h"
#include "trap.h"
#include "types.h"

static void sched_rq_push(struct cpu *cpu, struct task *task)
{
    if (task == NULL)
        panic("sched_rq_push: null task");
    if (task == cpu->idle_task)
        panic("sched_rq_push: idle task");
    if (task->state != TASK_STATE_READY)
        panic("sched_rq_push: task %u is not READY", task->id);
    if (list_contains(&cpu->runq, &task->run_node))
        panic("sched_rq_push: task %u is already queued", task->id);

    list_insert_last(&cpu->runq, &task->run_node);
}

static struct task *sched_rq_pop(struct cpu *cpu)
{
    list_node_t *node;
    struct task *task;

    node = list_delete_first(&cpu->runq);
    if (node == NULL)
        return NULL;

    task = list_node_parent(node, struct task, run_node);
    if (task->state != TASK_STATE_READY)
        panic("sched_rq_pop: head task %u is not READY", task->id);
    return task;
}

static struct task *sched_pick_next(struct cpu *cpu)
{
    struct task *task = sched_rq_pop(cpu);

    return task != NULL ? task : cpu->idle_task;
}

void sched_init(struct task *idle_task)
{
    struct cpu *cpu = this_cpu();

    if (arch_irq_enabled())
        panic("sched_init: interrupts must be disabled");
    if (idle_task == NULL)
        panic("sched_init: null idle task");
    if (cpu->current != NULL || cpu->idle_task != NULL)
        panic("sched_init: scheduler already initialized on cpu %u",
              cpu->cpu_index);
    if (idle_task->state != TASK_STATE_RUNNING)
        panic("sched_init: idle task %u is not RUNNING", idle_task->id);
    list_init(&cpu->runq);

    cpu->current = idle_task;
    cpu->idle_task = idle_task;
}

struct task *sched_current(void)
{
    return this_cpu()->current;
}

void sched_enqueue(struct task *task)
{
    struct cpu *cpu = this_cpu();

    if (arch_irq_enabled())
        panic("sched_enqueue: interrupts must be disabled");
    if (cpu->idle_task == NULL)
        panic("sched_enqueue: scheduler not initialized");
    if (task == NULL)
        panic("sched_enqueue: null task");
    if (task == cpu->idle_task)
        panic("sched_enqueue: cannot queue the idle task");
    if (task == cpu->current)
        panic("sched_enqueue: cannot queue the current task");
    if (task->state != TASK_STATE_READY)
        panic("sched_enqueue: task %u is not READY", task->id);
    if (list_contains(&cpu->runq, &task->run_node))
        panic("sched_enqueue: task %u is already queued", task->id);

    sched_rq_push(cpu, task);
}

void sched_yield(void)
{
    sched_schedule();
}

void sched_schedule(void)
{
    uint64_t flags = arch_irq_save();
    struct cpu *cpu = this_cpu();
    struct task *prev;
    struct task *next;

    if (in_irq_context())
        panic("sched_schedule: called from IRQ context");
    if (cpu->current == NULL || cpu->idle_task == NULL)
        panic("sched_schedule: scheduler not initialized");
    if (cpu->current->preempt_count != 0U)
        panic("sched_schedule: task %u has preempt_count=%u",
              cpu->current->id, cpu->current->preempt_count);

    atomic_store_release_u32(&cpu->need_resched, 0U);

    prev = cpu->current;
    if (prev->state != TASK_STATE_RUNNING)
        panic("sched_schedule: current task %u is not RUNNING", prev->id);
    if (list_contains(&cpu->runq, &prev->run_node))
        panic("sched_schedule: current task %u is on the run queue", prev->id);

    if (prev != cpu->idle_task) {
        prev->state = TASK_STATE_READY;
        sched_rq_push(cpu, prev);
    }

    next = sched_pick_next(cpu);
    if (next == prev) {
        next->state = TASK_STATE_RUNNING;
        arch_irq_restore(flags);
        return;
    }

    if (next->state != TASK_STATE_READY)
        panic("sched_schedule: next task %u is not READY", next->id);
    if (next->sp == 0U)
        panic("sched_schedule: next task %u has no saved SP", next->id);

    if (prev == cpu->idle_task)
        prev->state = TASK_STATE_READY;

    next->state = TASK_STATE_RUNNING;
    cpu->current = next;
    task_switch_raw(prev, next);
    arch_irq_restore(flags);
}
