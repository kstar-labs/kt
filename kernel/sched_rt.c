#include "sched_class.h"

#include "cpu.h"
#include "list.h"
#include "panic.h"
#include "task.h"
#include "types.h"

/*
 * RT scheduling class (phase 8).
 *
 * Effective RT priority is task_effective_rt_prio(task): sched.rt_priority
 * for FIFO/RR, or pi.priority for a NORMAL task temporarily boosted by
 * rt_mutex.  A NORMAL task with an active pi.priority is queued here as an effective
 * FIFO task.  Tasks are stored in per-priority FIFO lists with a bitmap for
 * highest-priority selection.
 *
 * The current RT task is requeued by sched_schedule(): FIFO/preempted tasks
 * go to the head of their priority queue (resume after a higher RT task),
 * while RR-slice expiry and sched_yield requeue at the tail.  That detail is
 * controlled by task.sched.rt_requeue_head, set by the core scheduler.
 */
static void rt_bitmap_set(struct cpu *cpu, uint32_t prio)
{
    cpu->rt_bitmap[prio / 64U] |= (1ULL << (prio % 64U));
}

static void rt_bitmap_clear(struct cpu *cpu, uint32_t prio)
{
    cpu->rt_bitmap[prio / 64U] &= ~(1ULL << (prio % 64U));
}

static int rt_highest_prio(const struct cpu *cpu)
{
    for (int word = (int)ARRAY_SIZE(cpu->rt_bitmap) - 1; word >= 0; word--) {
        uint64_t bits = cpu->rt_bitmap[word];

        if (bits == 0U)
            continue;
        for (int bit = 63; bit >= 0; bit--) {
            if ((bits & (1ULL << (uint32_t)bit)) != 0U)
                return word * 64 + bit;
        }
    }
    return -1;
}

static void rt_enqueue(struct cpu *cpu, struct task *task)
{
    uint32_t prio;
    bool head;

    if (cpu == NULL || task == NULL)
        panic("rt_enqueue: null cpu/task");
    if (task->sched.class != &sched_class_rt)
        panic("rt_enqueue: task %u has wrong class", task->id);
    if (!task_sched_is_rt(task))
        panic("rt_enqueue: task %u has no effective RT priority", task->id);
    if (task->sched.on_rq)
        panic("rt_enqueue: task %u is already on a run queue", task->id);
    if (task->state != TASK_STATE_READY)
        panic("rt_enqueue: task %u is not READY", task->id);
    if (task->cpu.affinity != cpu->cpu_index)
        panic("rt_enqueue: task %u affinity %u, cpu %u", task->id,
              task->cpu.affinity, cpu->cpu_index);

    prio = task_effective_rt_prio(task);
    if (prio < SCHED_RT_PRIO_MIN || prio > SCHED_RT_PRIO_MAX)
        panic("rt_enqueue: task %u invalid priority %u", task->id, prio);

    if (task->sched.policy == TASK_SCHED_RR && task->sched.rt_slice == 0U)
        task->sched.rt_slice = SCHED_RR_QUANTUM_TICKS;

    head = task->sched.rt_requeue_head;
    task->sched.rt_requeue_head = false;
    if (head)
        list_insert_first(&cpu->rt_queue[prio], &task->links.run);
    else
        list_insert_last(&cpu->rt_queue[prio], &task->links.run);

    rt_bitmap_set(cpu, prio);
    task->sched.on_rq = true;
}

static void rt_dequeue(struct cpu *cpu, struct task *task)
{
    uint32_t prio;

    if (cpu == NULL || task == NULL)
        panic("rt_dequeue: null cpu/task");
    if (task->sched.class != &sched_class_rt)
        panic("rt_dequeue: task %u has wrong class", task->id);
    if (!task->sched.on_rq)
        panic("rt_dequeue: task %u is not queued", task->id);

    prio = task_effective_rt_prio(task);
    if (prio >= SCHED_RT_PRIO_LEVELS ||
        !list_contains(&cpu->rt_queue[prio], &task->links.run)) {
        bool found = false;

        /*
         * Safety fallback if a priority/class transition was not requeued
         * atomically.  Normal phase-8 paths dequeue before changing policy.
         */
        for (uint32_t p = SCHED_RT_PRIO_MIN; p <= SCHED_RT_PRIO_MAX; p++) {
            if (list_contains(&cpu->rt_queue[p], &task->links.run)) {
                prio = p;
                found = true;
                break;
            }
        }
        if (!found)
            panic("rt_dequeue: task %u not in cpu %u RT queues", task->id,
                  cpu->cpu_index);
    }

    list_delete(&cpu->rt_queue[prio], &task->links.run);
    if (list_is_empty(&cpu->rt_queue[prio]))
        rt_bitmap_clear(cpu, prio);
    task->sched.on_rq = false;
    task->sched.rt_requeue_head = false;
}

static struct task *rt_pick_next(struct cpu *cpu)
{
    int prio;
    list_node_t *node;
    struct task *task;

    if (cpu == NULL)
        panic("rt_pick_next: null cpu");
    prio = rt_highest_prio(cpu);
    if (prio < 0)
        return NULL;
    node = list_delete_first(&cpu->rt_queue[(uint32_t)prio]);
    if (node == NULL)
        panic("rt_pick_next: bitmap/queue mismatch at prio %d", prio);
    if (list_is_empty(&cpu->rt_queue[(uint32_t)prio]))
        rt_bitmap_clear(cpu, (uint32_t)prio);

    task = list_node_parent(node, struct task, links.run);
    if (!task->sched.on_rq)
        panic("rt_pick_next: task %u was not on_rq", task->id);
    if (task->sched.class != &sched_class_rt)
        panic("rt_pick_next: task %u has wrong class", task->id);
    if (task->state != TASK_STATE_READY)
        panic("rt_pick_next: task %u is not READY", task->id);
    if (task_effective_rt_prio(task) != (uint32_t)prio)
        panic("rt_pick_next: task %u priority changed while queued",
              task->id);

    task->sched.on_rq = false;
    return task;
}

static bool rt_tick(struct cpu *cpu, struct task *task)
{
    (void)cpu;
    if (task == NULL)
        panic("rt_tick: null task");
    if (task->sched.class != &sched_class_rt)
        panic("rt_tick: task %u has wrong class", task->id);
    if (task->state != TASK_STATE_RUNNING)
        panic("rt_tick: task %u is not RUNNING", task->id);

    task->sched.runtime_ticks++;

    /*
     * A NORMAL task with a pi boost is effective-RT and FIFO-like.  A base
     * RR task stays round-robin unless inheritance actually raised it above
     * its base priority; base FIFO and effective-FIFO tasks are not
     * tick-preempted.
     */
    if (task->sched.policy == TASK_SCHED_FIFO)
        return false;
    if (task->sched.policy == TASK_SCHED_RR) {
        if (!task_rt_is_rr_effective(task))
            return false;
        if (task->sched.rt_slice > 0U)
            task->sched.rt_slice--;
        return task->sched.rt_slice == 0U;
    }
    return false;
}

const struct sched_class sched_class_rt = {
    .name = "rt",
    .enqueue = rt_enqueue,
    .dequeue = rt_dequeue,
    .pick_next = rt_pick_next,
    .tick = rt_tick,
};
