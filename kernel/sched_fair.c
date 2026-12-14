#include "sched_class.h"

#include "cpu.h"
#include "list.h"
#include "panic.h"
#include "task.h"
#include "types.h"

/*
 * One tick is charged as FAIR_TICK_DELTA * SCHED_WEIGHT_DEFAULT / weight
 * units of vruntime.  The exact scale is arbitrary; only the weight ratio
 * matters in phase 7a.  With weight 1024 this advances vruntime by 1024 per
 * tick, while weight 2048 advances by 512 (twice the CPU share).
 */
#define FAIR_TICK_DELTA 1024ULL

/*
 * Return the CPU's current minimum runnable fair vruntime.  The current
 * task is normally not in runq while RUNNING, so it is included explicitly;
 * that keeps a requeued current task and a newly woken task from starting
 * below the CPU's runnable floor.  An idle CPU with an empty queue has no
 * floor (zero).
 */
static uint64_t fair_vruntime_floor(struct cpu *cpu)
{
    uint64_t floor = 0U;
    bool found = false;
    struct task *current;

    if (!list_is_empty(&cpu->runq)) {
        list_node_t *node = list_first(&cpu->runq);
        struct task *first = list_node_parent(node, struct task, links.run);

        floor = first->sched.vruntime;
        found = true;
    }

    current = cpu->current;
    if (current != NULL && current->sched.class == &sched_class_fair) {
        if (!found || current->sched.vruntime < floor)
            floor = current->sched.vruntime;
        found = true;
    }

    return found ? floor : 0U;
}

static void fair_enqueue(struct cpu *cpu, struct task *task)
{
    uint64_t floor;
    list_node_t *pos = NULL;
    list_node_t *node;

    if (cpu == NULL || task == NULL)
        panic("fair_enqueue: null cpu/task");
    if (task->sched.class != &sched_class_fair)
        panic("fair_enqueue: task %u has wrong class", task->id);
    if (task->sched.on_rq)
        panic("fair_enqueue: task %u is already on a run queue", task->id);
    if (task->state != TASK_STATE_READY)
        panic("fair_enqueue: task %u is not READY", task->id);
    if (task->cpu.affinity != cpu->cpu_index)
        panic("fair_enqueue: task %u affinity %u, cpu %u", task->id,
              task->cpu.affinity, cpu->cpu_index);

    /*
     * Do not carry an unbounded sleep credit: a waking/new task enters at
     * no less than the current minimum runnable vruntime.  A task whose
     * stored vruntime is already higher keeps it.  This rule is simple and
     * bounded; it is revisited if fair wakeup placement needs refinement.
     */
    floor = fair_vruntime_floor(cpu);
    if (task->sched.vruntime < floor)
        task->sched.vruntime = floor;

    /* Stable order: equal-vruntime tasks stay behind earlier arrivals. */
    for (node = list_first(&cpu->runq); node != NULL;
         node = list_node_next(node)) {
        struct task *other = list_node_parent(node, struct task, links.run);

        if (task->sched.vruntime < other->sched.vruntime) {
            pos = node;
            break;
        }
    }

    if (pos != NULL)
        list_insert_before(&cpu->runq, pos, &task->links.run);
    else
        list_insert_last(&cpu->runq, &task->links.run);
    task->sched.on_rq = true;
}

static void fair_dequeue(struct cpu *cpu, struct task *task)
{
    if (cpu == NULL || task == NULL)
        panic("fair_dequeue: null cpu/task");
    if (task->sched.class != &sched_class_fair)
        panic("fair_dequeue: task %u has wrong class", task->id);
    if (!task->sched.on_rq)
        panic("fair_dequeue: task %u is not queued", task->id);
    if (!list_contains(&cpu->runq, &task->links.run))
        panic("fair_dequeue: task %u is not in cpu %u runq", task->id,
              cpu->cpu_index);

    list_delete(&cpu->runq, &task->links.run);
    task->sched.on_rq = false;
}

static struct task *fair_pick_next(struct cpu *cpu)
{
    list_node_t *node;
    struct task *task;

    if (cpu == NULL)
        panic("fair_pick_next: null cpu");

    node = list_delete_first(&cpu->runq);
    if (node == NULL)
        return NULL;

    task = list_node_parent(node, struct task, links.run);
    if (!task->sched.on_rq)
        panic("fair_pick_next: task %u was not on_rq", task->id);
    if (task->sched.class != &sched_class_fair)
        panic("fair_pick_next: task %u has wrong class", task->id);
    if (task->state != TASK_STATE_READY)
        panic("fair_pick_next: task %u is not READY", task->id);

    task->sched.on_rq = false;
    return task;
}

static bool fair_tick(struct cpu *cpu, struct task *task)
{
    uint64_t delta;

    (void)cpu;
    if (task == NULL)
        panic("fair_tick: null task");
    if (task->sched.class != &sched_class_fair)
        panic("fair_tick: task %u has wrong class", task->id);
    if (task->state != TASK_STATE_RUNNING)
        panic("fair_tick: task %u is not RUNNING", task->id);
    if (task->sched.weight < SCHED_WEIGHT_MIN || task->sched.weight > SCHED_WEIGHT_MAX)
        panic("fair_tick: task %u has invalid weight %u", task->id,
              task->sched.weight);

    task->sched.runtime_ticks++;
    delta = ((uint64_t)FAIR_TICK_DELTA * SCHED_WEIGHT_DEFAULT) /
            (uint64_t)task->sched.weight;
    if (delta == 0U)
        delta = 1U;

    if (task->sched.vruntime > ~(uint64_t)0U - delta)
        task->sched.vruntime = ~(uint64_t)0U;
    else
        task->sched.vruntime += delta;
    return true;
}

const struct sched_class sched_class_fair = {
    .name = "fair",
    .enqueue = fair_enqueue,
    .dequeue = fair_dequeue,
    .pick_next = fair_pick_next,
    .tick = fair_tick,
};
