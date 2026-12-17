#include "kt/sched_class.h"
#include "kt/host.h"

#include "kt/kernel_cpu.h"
#include "kt/task.h"

/*
 * idle 类：每个 CPU 的 idle 任务从不入队。它是没有更高优先级类
 * 可运行任务时的最终兜底。
 */
static void idle_enqueue(struct kt_cpu *cpu, struct kt_task *task)
{
    (void)cpu;
    (void)task;
    kt_host_panic("idle_enqueue: idle class cannot be queued");
}

static void idle_dequeue(struct kt_cpu *cpu, struct kt_task *task)
{
    (void)cpu;
    (void)task;
    kt_host_panic("idle_dequeue: idle class cannot be dequeued");
}

static struct kt_task *idle_pick_next(struct kt_cpu *cpu)
{
    if (cpu == NULL || cpu->idle_task == NULL)
        kt_host_panic("idle_pick_next: no idle task");
    return cpu->idle_task;
}

static bool idle_tick(struct kt_cpu *cpu, struct kt_task *task)
{
    (void)cpu;
    (void)task;
    return true;
}

const struct kt_sched_class kt_sched_class_idle = {
    .name = "idle",
    .enqueue = idle_enqueue,
    .dequeue = idle_dequeue,
    .pick_next = idle_pick_next,
    .tick = idle_tick,
};
