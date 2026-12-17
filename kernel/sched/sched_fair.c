#include "kt/sched_class.h"
#include "kt/host.h"

#include "kt/kernel_cpu.h"
#include "kt/list.h"
#include "kt/task.h"
#include "kt/types.h"

/*
 * 每个 tick 计入 FAIR_TICK_DELTA * KT_SCHED_WEIGHT_DEFAULT / weight 个 vruntime
 * 单位。具体刻度是任意选定的；在阶段 7a 中只有权重比例有意义。
 * 权重为 1024 时，每个 tick 使 vruntime 增加 1024；权重为 2048 时则增加
 * 512（获得两倍的 CPU 份额）。
 */
#define FAIR_TICK_DELTA 1024ULL

/*
 * 返回该 CPU 当前可运行 fair 任务的最小 vruntime。current 任务在 RUNNING
 * 时通常不在 runq 中，因此这里显式将其计入；这样可避免重新入队的
 * current 任务和新唤醒任务从低于该 CPU 可运行下限的 vruntime 开始。
 * 队列为空的 idle CPU 没有下限（视为 0）。
 */
static uint64_t fair_vruntime_floor(struct kt_cpu *cpu)
{
    uint64_t floor = 0U;
    bool found = false;
    struct kt_task *current;

    if (!kt_list_is_empty(&cpu->runq)) {
        kt_list_node_t *node = kt_list_first(&cpu->runq);
        struct kt_task *first = kt_list_node_parent(node, struct kt_task, links.run);

        floor = first->sched.vruntime;
        found = true;
    }

    current = cpu->current;
    if (current != NULL && current->sched.class == &kt_sched_class_fair) {
        if (!found || current->sched.vruntime < floor)
            floor = current->sched.vruntime;
        found = true;
    }

    return found ? floor : 0U;
}

static void fair_enqueue(struct kt_cpu *cpu, struct kt_task *task)
{
    uint64_t floor;
    kt_list_node_t *pos = NULL;
    kt_list_node_t *node;

    if (cpu == NULL || task == NULL)
        kt_host_panic("fair_enqueue: null cpu/task");
    if (task->sched.class != &kt_sched_class_fair)
        kt_host_panic("fair_enqueue: task %u has wrong class", task->id);
    if (task->sched.on_rq)
        kt_host_panic("fair_enqueue: task %u is already on a run queue", task->id);
    if (task->state != KT_TASK_STATE_READY)
        kt_host_panic("fair_enqueue: task %u is not READY", task->id);
    if (task->cpu.affinity != cpu->cpu_index)
        kt_host_panic("fair_enqueue: task %u affinity %u, cpu %u", task->id, task->cpu.affinity, cpu->cpu_index);

    /*
     * 不要携带无界的睡眠补偿：被唤醒/新建的任务进入时，其 vruntime 不得
     * 低于当前最小可运行 vruntime。任务的已保存 vruntime 更高时保持不变。
     * 该规则简单且有界；如果 fair 唤醒放置需要改进，会重新审视这条规则。
     */
    floor = fair_vruntime_floor(cpu);
    if (task->sched.vruntime < floor)
        task->sched.vruntime = floor;

    /*
     * 显式 yield：把 vruntime 抬到当前 runq 末尾，再按稳定顺序插入，使任务
     * 排到同 CPU 上所有现有 fair 可运行任务之后。抬升而不是直接插到队尾，
     * 是为了保持 runq 的 vruntime 升序不变量；只有一个可运行任务时 runq
     * 为空，仍会立即选回自己。
     */
    if (task->sched.yield_requested) {
        if (!kt_list_is_empty(&cpu->runq)) {
            node = kt_list_last(&cpu->runq);
            struct kt_task *last = kt_list_node_parent(node, struct kt_task, links.run);

            if (task->sched.vruntime < last->sched.vruntime)
                task->sched.vruntime = last->sched.vruntime;
        }
        task->sched.yield_requested = false;
    }

    /* 稳定顺序：vruntime 相同的任务排在更早到达者之后。 */
    for (node = kt_list_first(&cpu->runq); node != NULL; node = kt_list_node_next(node)) {
        struct kt_task *other = kt_list_node_parent(node, struct kt_task, links.run);

        if (task->sched.vruntime < other->sched.vruntime) {
            pos = node;
            break;
        }
    }

    if (pos != NULL)
        kt_list_insert_before(&cpu->runq, pos, &task->links.run);
    else
        kt_list_insert_last(&cpu->runq, &task->links.run);
    task->sched.on_rq = true;
}

static void fair_dequeue(struct kt_cpu *cpu, struct kt_task *task)
{
    if (cpu == NULL || task == NULL)
        kt_host_panic("fair_dequeue: null cpu/task");
    if (task->sched.class != &kt_sched_class_fair)
        kt_host_panic("fair_dequeue: task %u has wrong class", task->id);
    if (!task->sched.on_rq)
        kt_host_panic("fair_dequeue: task %u is not queued", task->id);
    if (!kt_list_contains(&cpu->runq, &task->links.run))
        kt_host_panic("fair_dequeue: task %u is not in cpu %u runq", task->id, cpu->cpu_index);

    kt_list_delete(&cpu->runq, &task->links.run);
    task->sched.on_rq = false;
}

static struct kt_task *fair_pick_next(struct kt_cpu *cpu)
{
    kt_list_node_t *node;
    struct kt_task *task;

    if (cpu == NULL)
        kt_host_panic("fair_pick_next: null cpu");

    node = kt_list_delete_first(&cpu->runq);
    if (node == NULL)
        return NULL;

    task = kt_list_node_parent(node, struct kt_task, links.run);
    if (!task->sched.on_rq)
        kt_host_panic("fair_pick_next: task %u was not on_rq", task->id);
    if (task->sched.class != &kt_sched_class_fair)
        kt_host_panic("fair_pick_next: task %u has wrong class", task->id);
    if (task->state != KT_TASK_STATE_READY)
        kt_host_panic("fair_pick_next: task %u is not READY", task->id);

    task->sched.on_rq = false;
    return task;
}

static bool fair_tick(struct kt_cpu *cpu, struct kt_task *task)
{
    uint64_t delta;

    (void)cpu;
    if (task == NULL)
        kt_host_panic("fair_tick: null task");
    if (task->sched.class != &kt_sched_class_fair)
        kt_host_panic("fair_tick: task %u has wrong class", task->id);
    if (task->state != KT_TASK_STATE_RUNNING)
        kt_host_panic("fair_tick: task %u is not RUNNING", task->id);
    if (task->sched.weight < KT_SCHED_WEIGHT_MIN || task->sched.weight > KT_SCHED_WEIGHT_MAX)
        kt_host_panic("fair_tick: task %u has invalid weight %u", task->id, task->sched.weight);

    task->sched.runtime_ticks++;
    delta = ((uint64_t)FAIR_TICK_DELTA * KT_SCHED_WEIGHT_DEFAULT) / (uint64_t)task->sched.weight;
    if (delta == 0U)
        delta = 1U;

    if (task->sched.vruntime > ~(uint64_t)0U - delta)
        task->sched.vruntime = ~(uint64_t)0U;
    else
        task->sched.vruntime += delta;
    return true;
}

const struct kt_sched_class kt_sched_class_fair = {
    .name = "fair",
    .enqueue = fair_enqueue,
    .dequeue = fair_dequeue,
    .pick_next = fair_pick_next,
    .tick = fair_tick,
};
