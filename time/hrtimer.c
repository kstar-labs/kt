#include "hrtimer.h"

#include "kernel_cpu.h"
#include "latency.h"
#include "list.h"
#include "panic.h"
#include "sched.h"
#include "task.h"
#include "time.h"
#include "time_internal.h"
#include "types.h"

/*
 * 每 CPU 的高精度 deadline 队列。它由时间模块拥有，并由调度器的
 * cpu->rq_lock 保护（队列中的任务状态也由该锁保护），使用
 * task.links.hrtimer。定时器 ISR 在持有该锁时调用 hrtimer_expire_locked()；
 * 普通唤醒则通过 sched_wake_locked() 调用 hrtimer_cancel_locked()。
 */
uint64_t hrtimer_next_deadline_ns_locked(struct cpu *cpu)
{
    struct time_cpu *tc = time_cpu_of(cpu->cpu_index);
    list_node_t *node;
    uint64_t best = 0U;

    for (node = list_first(&tc->hrtimerq); node != NULL;
         node = list_node_next(node)) {
        struct task *task = list_node_parent(node, struct task, links.hrtimer);
        uint64_t deadline = task->timing.hrtimer_deadline_ns;

        if (deadline == 0U)
            panic("hrtimer_next: task %u on queue without deadline",
                  task->id);
        if (best == 0U || deadline < best)
            best = deadline;
    }
    return best;
}

void hrtimer_cancel_locked(struct cpu *cpu, struct task *task)
{
    struct time_cpu *tc;

    if (cpu == NULL || task == NULL)
        panic("hrtimer_cancel_locked: null cpu/task");
    if (task->timing.hrtimer_deadline_ns == 0U)
        return;

    tc = time_cpu_of(cpu->cpu_index);
    if (!list_contains(&tc->hrtimerq, &task->links.hrtimer))
        panic("hrtimer_cancel_locked: task %u not on cpu %u hrtimerq",
              task->id, cpu->cpu_index);

    list_delete(&tc->hrtimerq, &task->links.hrtimer);
    task->timing.hrtimer_deadline_ns = 0U;
}

void hrtimer_start_locked(struct cpu *cpu, struct task *task,
                          uint64_t deadline_ns)
{
    struct time_cpu *tc;

    if (cpu == NULL || task == NULL)
        panic("hrtimer_start_locked: null cpu/task");
    if (deadline_ns == 0U)
        panic("hrtimer_start_locked: zero deadline");
    if (task->timing.hrtimer_deadline_ns != 0U)
        panic("hrtimer_start_locked: task %u already has a deadline", task->id);

    tc = time_cpu_of(cpu->cpu_index);
    if (list_contains(&tc->hrtimerq, &task->links.hrtimer))
        panic("hrtimer_start_locked: task %u already queued", task->id);

    task->timing.hrtimer_deadline_ns = deadline_ns;
    task->timing.timer_irq_latency_ns = 0U;
    list_insert_last(&tc->hrtimerq, &task->links.hrtimer);
}

bool hrtimer_expire_locked(struct cpu *cpu, uint64_t isr_now_ns)
{
    struct time_cpu *tc = time_cpu_of(cpu->cpu_index);
    list_node_t *node = list_first(&tc->hrtimerq);
    bool woke = false;

    while (node != NULL) {
        list_node_t *next = list_node_next(node);
        struct task *task = list_node_parent(node, struct task, links.hrtimer);

        if (task->timing.hrtimer_deadline_ns != 0U &&
            isr_now_ns >= task->timing.hrtimer_deadline_ns) {
            uint64_t deadline = task->timing.hrtimer_deadline_ns;

            list_delete(&tc->hrtimerq, &task->links.hrtimer);
            task->timing.hrtimer_deadline_ns = 0U;

            if (task->state == TASK_STATE_BLOCKED) {
                task->timing.timer_irq_latency_ns =
                    isr_now_ns >= deadline ? isr_now_ns - deadline : 0U;
                latency_timer_irq(task->timing.timer_irq_latency_ns);
                if (sched_wake_locked(cpu, task))
                    woke = true;
            }
        }
        node = next;
    }
    return woke;
}

bool hrtimer_queue_empty(struct cpu *cpu)
{
    if (cpu == NULL)
        panic("hrtimer_queue_empty: null cpu");
    return list_is_empty(&time_cpu_of(cpu->cpu_index)->hrtimerq);
}

bool hrtimer_available(void)
{
    return time_highres_available() && time_tsc_deadline_supported();
}
