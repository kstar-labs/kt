#include "hrtimer.h"

#include "cpu.h"
#include "latency.h"
#include "list.h"
#include "panic.h"
#include "sched.h"
#include "task.h"
#include "time.h"
#include "types.h"

/*
 * Per-CPU high-resolution deadline queue.  It is protected by cpu->rq_lock
 * and uses task.links.hrtimer.  The timer ISR calls hrtimer_expire_locked()
 * with that lock held; ordinary wakeups call hrtimer_cancel_locked() through
 * sched_wake_locked().
 */
uint64_t hrtimer_next_deadline_ns_locked(struct cpu *cpu)
{
    list_node_t *node;
    uint64_t best = 0U;

    for (node = list_first(&cpu->hrtimerq); node != NULL;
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
    if (cpu == NULL || task == NULL)
        panic("hrtimer_cancel_locked: null cpu/task");
    if (task->timing.hrtimer_deadline_ns == 0U)
        return;
    if (!list_contains(&cpu->hrtimerq, &task->links.hrtimer))
        panic("hrtimer_cancel_locked: task %u not on cpu %u hrtimerq",
              task->id, cpu->cpu_index);

    list_delete(&cpu->hrtimerq, &task->links.hrtimer);
    task->timing.hrtimer_deadline_ns = 0U;
}

bool hrtimer_expire_locked(struct cpu *cpu, uint64_t isr_now_ns)
{
    list_node_t *node = list_first(&cpu->hrtimerq);
    bool woke = false;

    while (node != NULL) {
        list_node_t *next = list_node_next(node);
        struct task *task = list_node_parent(node, struct task, links.hrtimer);

        if (task->timing.hrtimer_deadline_ns != 0U &&
            isr_now_ns >= task->timing.hrtimer_deadline_ns) {
            uint64_t deadline = task->timing.hrtimer_deadline_ns;

            list_delete(&cpu->hrtimerq, &task->links.hrtimer);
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

bool hrtimer_available(void)
{
    return time_highres_available() && time_tsc_deadline_supported();
}
