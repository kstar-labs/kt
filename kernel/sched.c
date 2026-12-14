#include "sched.h"

#include "cpu.h"
#include "panic.h"
#include "task.h"
#include "types.h"

static void sched_rq_push(struct cpu *cpu, struct task *task)
{
    if (task == NULL)
        panic("sched_rq_push: null task");
    if (task == cpu->idle_task)
        panic("sched_rq_push: idle task");
    if (task->state != TASK_STATE_READY)
        panic("sched_rq_push: task %u is not READY", task->id);
    if (task->on_rq)
        panic("sched_rq_push: task %u is already queued", task->id);

    task->rq_next = NULL;
    if (cpu->runq_tail != NULL)
        cpu->runq_tail->rq_next = task;
    else
        cpu->runq_head = task;
    cpu->runq_tail = task;
    cpu->runq_len++;
    task->on_rq = true;
}

static struct task *sched_rq_pop(struct cpu *cpu)
{
    struct task *task = cpu->runq_head;

    if (task == NULL)
        return NULL;
    if (!task->on_rq)
        panic("sched_rq_pop: head task %u is not on_rq", task->id);
    if (task->state != TASK_STATE_READY)
        panic("sched_rq_pop: head task %u is not READY", task->id);
    if (cpu->runq_len == 0U)
        panic("sched_rq_pop: runq_len is zero");

    cpu->runq_head = task->rq_next;
    if (cpu->runq_head == NULL)
        cpu->runq_tail = NULL;
    task->rq_next = NULL;
    task->on_rq = false;
    cpu->runq_len--;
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
    if (idle_task->on_rq)
        panic("sched_init: idle task %u is queued", idle_task->id);

    cpu->current = idle_task;
    cpu->idle_task = idle_task;
    cpu->runq_head = NULL;
    cpu->runq_tail = NULL;
    cpu->runq_len = 0U;

    idle_task->on_rq = false;
    idle_task->rq_next = NULL;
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
    if (task->on_rq)
        panic("sched_enqueue: task %u is already queued", task->id);

    sched_rq_push(cpu, task);
}

void sched_yield(void)
{
    sched_schedule();
}

void sched_schedule(void)
{
    struct cpu *cpu = this_cpu();
    struct task *prev;
    struct task *next;

    if (arch_irq_enabled())
        panic("sched_schedule: interrupts must be disabled");
    if (cpu->current == NULL || cpu->idle_task == NULL)
        panic("sched_schedule: scheduler not initialized");

    prev = cpu->current;
    if (prev->state != TASK_STATE_RUNNING)
        panic("sched_schedule: current task %u is not RUNNING", prev->id);
    if (prev->on_rq)
        panic("sched_schedule: current task %u is on the run queue", prev->id);

    if (prev != cpu->idle_task) {
        prev->state = TASK_STATE_READY;
        sched_rq_push(cpu, prev);
    }

    next = sched_pick_next(cpu);
    if (next == prev) {
        next->state = TASK_STATE_RUNNING;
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
}
