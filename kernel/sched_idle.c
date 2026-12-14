#include "sched_class.h"

#include "cpu.h"
#include "panic.h"
#include "task.h"

/*
 * Idle class: the per-CPU idle task is never queued.  It is the final
 * fallback when no higher-priority class has a runnable task.
 */
static void idle_enqueue(struct cpu *cpu, struct task *task)
{
    (void)cpu;
    (void)task;
    panic("idle_enqueue: idle class cannot be queued");
}

static void idle_dequeue(struct cpu *cpu, struct task *task)
{
    (void)cpu;
    (void)task;
    panic("idle_dequeue: idle class cannot be dequeued");
}

static struct task *idle_pick_next(struct cpu *cpu)
{
    if (cpu == NULL || cpu->idle_task == NULL)
        panic("idle_pick_next: no idle task");
    return cpu->idle_task;
}

static void idle_tick(struct cpu *cpu, struct task *task)
{
    (void)cpu;
    (void)task;
}

const struct sched_class sched_class_idle = {
    .name = "idle",
    .enqueue = idle_enqueue,
    .dequeue = idle_dequeue,
    .pick_next = idle_pick_next,
    .tick = idle_tick,
};
