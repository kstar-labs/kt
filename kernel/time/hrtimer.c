#include "kt/hrtimer.h"
#include "kt/host.h"

#include "kt/kernel_cpu.h"
#include "kt/list.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/time.h"
#include "time_internal.h"
#include "kt/types.h"

/*
 * 每 CPU 的高精度 deadline 队列。它由时间模块拥有，并由调度器的
 * cpu->rq_lock 保护（队列中的任务状态也由该锁保护），使用
 * task.links.hrtimer。定时器 ISR 在持有该锁时调用 kt_hrtimer_expire_locked()；
 * 普通唤醒则通过 kt_sched_wake_locked() 调用 kt_hrtimer_cancel_locked()。
 */
uint64_t kt_hrtimer_next_deadline_ns_locked(struct kt_cpu *cpu)
{
    struct time_cpu *tc = time_cpu_of(cpu->cpu_index);
    kt_list_node_t *node;
    uint64_t best = 0U;

    for (node = kt_list_first(&tc->hrtimerq); node != NULL;
         node = kt_list_node_next(node)) {
        struct kt_task *task = kt_list_node_parent(node, struct kt_task, links.hrtimer);
        uint64_t deadline = task->timing.hrtimer_deadline_ns;

        if (deadline == 0U)
            kt_host_panic("hrtimer_next: task %u on queue without deadline",
                  task->id);
        if (best == 0U || deadline < best)
            best = deadline;
    }
    return best;
}

void kt_hrtimer_cancel_locked(struct kt_cpu *cpu, struct kt_task *task)
{
    struct time_cpu *tc;

    if (cpu == NULL || task == NULL)
        kt_host_panic("hrtimer_cancel_locked: null cpu/task");
    if (task->timing.hrtimer_deadline_ns == 0U)
        return;

    tc = time_cpu_of(cpu->cpu_index);
    if (!kt_list_contains(&tc->hrtimerq, &task->links.hrtimer))
        kt_host_panic("hrtimer_cancel_locked: task %u not on cpu %u hrtimerq",
              task->id, cpu->cpu_index);

    kt_list_delete(&tc->hrtimerq, &task->links.hrtimer);
    task->timing.hrtimer_deadline_ns = 0U;
}

void kt_hrtimer_start_locked(struct kt_cpu *cpu, struct kt_task *task,
                          uint64_t deadline_ns)
{
    struct time_cpu *tc;

    if (cpu == NULL || task == NULL)
        kt_host_panic("hrtimer_start_locked: null cpu/task");
    if (deadline_ns == 0U)
        kt_host_panic("hrtimer_start_locked: zero deadline");
    if (task->timing.hrtimer_deadline_ns != 0U)
        kt_host_panic("hrtimer_start_locked: task %u already has a deadline", task->id);

    tc = time_cpu_of(cpu->cpu_index);
    if (kt_list_contains(&tc->hrtimerq, &task->links.hrtimer))
        kt_host_panic("hrtimer_start_locked: task %u already queued", task->id);

    task->timing.hrtimer_deadline_ns = deadline_ns;
    task->timing.timer_irq_latency_ns = 0U;
    kt_list_insert_last(&tc->hrtimerq, &task->links.hrtimer);
}

bool kt_hrtimer_expire_locked(struct kt_cpu *cpu, uint64_t isr_now_ns)
{
    struct time_cpu *tc = time_cpu_of(cpu->cpu_index);
    kt_list_node_t *node = kt_list_first(&tc->hrtimerq);
    bool woke = false;

    while (node != NULL) {
        kt_list_node_t *next = kt_list_node_next(node);
        struct kt_task *task = kt_list_node_parent(node, struct kt_task, links.hrtimer);

        if (task->timing.hrtimer_deadline_ns != 0U &&
            isr_now_ns >= task->timing.hrtimer_deadline_ns) {
            uint64_t deadline = task->timing.hrtimer_deadline_ns;

            kt_list_delete(&tc->hrtimerq, &task->links.hrtimer);
            task->timing.hrtimer_deadline_ns = 0U;

            if (task->state == KT_TASK_STATE_BLOCKED) {
                task->timing.timer_irq_latency_ns =
                    isr_now_ns >= deadline ? isr_now_ns - deadline : 0U;
                kt_host_latency_timer_irq(task->timing.timer_irq_latency_ns);
                if (kt_sched_wake_locked(cpu, task))
                    woke = true;
            }
        }
        node = next;
    }
    return woke;
}

bool kt_hrtimer_queue_empty(struct kt_cpu *cpu)
{
    if (cpu == NULL)
        kt_host_panic("hrtimer_queue_empty: null cpu");
    return kt_list_is_empty(&time_cpu_of(cpu->cpu_index)->hrtimerq);
}

bool kt_hrtimer_available(void)
{
    return kt_time_highres_available() && kt_time_oneshot_supported();
}
