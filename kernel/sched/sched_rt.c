#include "kt/sched_class.h"
#include "kt/host.h"

#include "kt/kernel_cpu.h"
#include "kt/list.h"
#include "kt/task.h"
#include "kt/types.h"

/*
 * RT 调度类（阶段 8）。
 *
 * 有效 RT 优先级由 kt_task_effective_rt_prio(task) 给出：FIFO/RR 任务
 * 取 sched.rt_priority；被 rt_mutex 临时提升的 NORMAL 任务取
 * pi.priority。带有生效的 pi.priority 的 NORMAL 任务会作为有效 FIFO 任务
 * 在此入队。任务按优先级存放在各自的 FIFO 链表中，并使用位图选择最高
 * 优先级。
 *
 * 当前 RT 任务由 kt_sched_schedule() 重新入队：FIFO 任务和被抢占的任务回到
 * 其优先级队列的队首（以便在更高 RT 任务结束后继续运行）；RR 时间片耗尽
 * 以及调用 kt_sched_yield 的任务则重新排到队尾。这个细节由核心调度器设置的
 * task.sched.rt_requeue_head 控制。
 */
static void rt_bitmap_set(struct kt_cpu *cpu, uint32_t prio)
{
    cpu->rt_bitmap[prio / 64U] |= (1ULL << (prio % 64U));
}

static void rt_bitmap_clear(struct kt_cpu *cpu, uint32_t prio)
{
    cpu->rt_bitmap[prio / 64U] &= ~(1ULL << (prio % 64U));
}

static int rt_highest_prio(const struct kt_cpu *cpu)
{
    for (int word = (int)KT_ARRAY_SIZE(cpu->rt_bitmap) - 1; word >= 0; word--) {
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

static void rt_enqueue(struct kt_cpu *cpu, struct kt_task *task)
{
    uint32_t prio;
    bool head;

    if (cpu == NULL || task == NULL)
        kt_host_panic("rt_enqueue: null cpu/task");
    if (task->sched.class != &kt_sched_class_rt)
        kt_host_panic("rt_enqueue: task %u has wrong class", task->id);
    if (!kt_task_sched_is_rt(task))
        kt_host_panic("rt_enqueue: task %u has no effective RT priority", task->id);
    if (task->sched.on_rq)
        kt_host_panic("rt_enqueue: task %u is already on a run queue", task->id);
    if (task->state != KT_TASK_STATE_READY)
        kt_host_panic("rt_enqueue: task %u is not READY", task->id);
    if (task->cpu.affinity != cpu->cpu_index)
        kt_host_panic("rt_enqueue: task %u affinity %u, cpu %u", task->id, task->cpu.affinity, cpu->cpu_index);

    prio = kt_task_effective_rt_prio(task);
    if (prio < KT_SCHED_RT_PRIO_MIN || prio > KT_SCHED_RT_PRIO_MAX)
        kt_host_panic("rt_enqueue: task %u invalid priority %u", task->id, prio);

    if (task->sched.policy == KT_TASK_SCHED_RR && task->sched.rt_slice == 0U)
        task->sched.rt_slice = KT_SCHED_RR_QUANTUM_TICKS;

    head = task->sched.rt_requeue_head;
    task->sched.rt_requeue_head = false;
    if (head)
        kt_list_insert_first(&cpu->rt_queue[prio], &task->links.run);
    else
        kt_list_insert_last(&cpu->rt_queue[prio], &task->links.run);

    rt_bitmap_set(cpu, prio);
    task->sched.on_rq = true;
}

static void rt_dequeue(struct kt_cpu *cpu, struct kt_task *task)
{
    uint32_t prio;

    if (cpu == NULL || task == NULL)
        kt_host_panic("rt_dequeue: null cpu/task");
    if (task->sched.class != &kt_sched_class_rt)
        kt_host_panic("rt_dequeue: task %u has wrong class", task->id);
    if (!task->sched.on_rq)
        kt_host_panic("rt_dequeue: task %u is not queued", task->id);

    prio = kt_task_effective_rt_prio(task);
    if (prio >= KT_SCHED_RT_PRIO_LEVELS || !kt_list_contains(&cpu->rt_queue[prio], &task->links.run)) {
        bool found = false;

        /*
         * 如果优先级/调度类转换没有原子地完成重新入队，这里是安全回退。
         * 阶段 8 的正常路径都会先出队再修改策略。
         */
        for (uint32_t p = KT_SCHED_RT_PRIO_MIN; p <= KT_SCHED_RT_PRIO_MAX; p++) {
            if (kt_list_contains(&cpu->rt_queue[p], &task->links.run)) {
                prio = p;
                found = true;
                break;
            }
        }
        if (!found)
            kt_host_panic("rt_dequeue: task %u not in cpu %u RT queues", task->id, cpu->cpu_index);
    }

    kt_list_delete(&cpu->rt_queue[prio], &task->links.run);
    if (kt_list_is_empty(&cpu->rt_queue[prio]))
        rt_bitmap_clear(cpu, prio);
    task->sched.on_rq = false;
    task->sched.rt_requeue_head = false;
}

static struct kt_task *rt_pick_next(struct kt_cpu *cpu)
{
    int prio;
    kt_list_node_t *node;
    struct kt_task *task;

    if (cpu == NULL)
        kt_host_panic("rt_pick_next: null cpu");
    prio = rt_highest_prio(cpu);
    if (prio < 0)
        return NULL;
    node = kt_list_delete_first(&cpu->rt_queue[(uint32_t)prio]);
    if (node == NULL)
        kt_host_panic("rt_pick_next: bitmap/queue mismatch at prio %d", prio);
    if (kt_list_is_empty(&cpu->rt_queue[(uint32_t)prio]))
        rt_bitmap_clear(cpu, (uint32_t)prio);

    task = kt_list_node_parent(node, struct kt_task, links.run);
    if (!task->sched.on_rq)
        kt_host_panic("rt_pick_next: task %u was not on_rq", task->id);
    if (task->sched.class != &kt_sched_class_rt)
        kt_host_panic("rt_pick_next: task %u has wrong class", task->id);
    if (task->state != KT_TASK_STATE_READY)
        kt_host_panic("rt_pick_next: task %u is not READY", task->id);
    if (kt_task_effective_rt_prio(task) != (uint32_t)prio)
        kt_host_panic("rt_pick_next: task %u priority changed while queued", task->id);

    task->sched.on_rq = false;
    return task;
}

static bool rt_tick(struct kt_cpu *cpu, struct kt_task *task)
{
    (void)cpu;
    if (task == NULL)
        kt_host_panic("rt_tick: null task");
    if (task->sched.class != &kt_sched_class_rt)
        kt_host_panic("rt_tick: task %u has wrong class", task->id);
    if (task->state != KT_TASK_STATE_RUNNING)
        kt_host_panic("rt_tick: task %u is not RUNNING", task->id);

    task->sched.runtime_ticks++;

    /*
     * 被 PI 提升的 NORMAL 任务是有效 RT 任务，行为类似 FIFO。基础策略为
     * RR 的任务仍按轮转处理，除非继承确实把它提升到高于基础优先级；
     * 基础 FIFO 和有效 FIFO 任务不会被 tick 抢占。
     */
    if (task->sched.policy == KT_TASK_SCHED_FIFO)
        return false;
    if (task->sched.policy == KT_TASK_SCHED_RR) {
        if (!kt_task_rt_is_rr_effective(task))
            return false;
        if (task->sched.rt_slice > 0U)
            task->sched.rt_slice--;
        return task->sched.rt_slice == 0U;
    }
    return false;
}

const struct kt_sched_class kt_sched_class_rt = {
    .name = "rt",
    .enqueue = rt_enqueue,
    .dequeue = rt_dequeue,
    .pick_next = rt_pick_next,
    .tick = rt_tick,
};
