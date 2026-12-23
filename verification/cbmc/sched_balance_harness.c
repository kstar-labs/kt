#include "kt/kernel_cpu.h"
#include "kt/list.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"
#include "sched_internal.h"

extern struct kt_cpu kt_cpus[KT_MAX_CPUS];
extern uint32_t cbmc_local_cpu;
extern uint32_t cbmc_balance_ticks[KT_MAX_CPUS];
extern uint32_t cbmc_balance_kick_count;

static struct kt_task idle0;
static struct kt_task idle1;
static struct kt_task balance_pinned;
static struct kt_task balance_free;
static struct kt_task migrate_task;
static struct kt_task sleeping_task;

static void init_cpu(uint32_t index, struct kt_task *idle)
{
    uint32_t p;
    uint32_t w;
    struct kt_cpu *cpu = &kt_cpus[index];

    cpu->cpu_index = index;
    cpu->current = idle;
    cpu->idle_task = idle;
    cpu->finish_task = NULL;
    cpu->next_task = NULL;
    cpu->online = 1U;
    cpu->need_resched = 0U;
    cpu->rq_lock.lock = 0U;
    kt_list_init(&cpu->runq);
    kt_list_init(&cpu->sleepq);
    for (p = 0U; p < KT_SCHED_RT_PRIO_LEVELS; p++)
        kt_list_init(&cpu->rt_queue[p]);
    for (w = 0U; w < KT_ARRAY_SIZE(cpu->rt_bitmap); w++)
        cpu->rt_bitmap[w] = 0U;
}

static void init_idle(struct kt_task *idle, uint32_t index)
{
    idle->id = 100U + index;
    idle->state = KT_TASK_STATE_RUNNING;
    idle->sched.class = &kt_sched_class_idle;
    idle->sched.on_rq = false;
    idle->cpu.affinity = index;
}

static void init_fair(struct kt_task *task, uint32_t id, uint32_t cpu,
                      bool pinned)
{
    task->id = id;
    task->state = KT_TASK_STATE_READY;
    task->sched.class = &kt_sched_class_fair;
    task->sched.on_rq = false;
    task->sched.policy = KT_TASK_SCHED_NORMAL;
    task->sched.weight = 1024U;
    task->sched.vruntime = 0U;
    task->cpu.affinity = cpu;
    task->cpu.pinned = pinned;
    task->cpu.on_cpu = false;
    task->cpu.wake_pending = false;
    task->cpu.switching_out = false;
    task->timing.hrtimer_deadline_ns = 0U;
}

/*
 * CBMC harness for kt_sched_choose_cpu_unpinned(), kt_sched_balance_idle()
 * and kt_task_set_affinity(). The scheduler lock-pair and context-switch side
 * effects are stubbed; class queue operations and task/stay-sleep bookkeeping
 * are the real sched_balance.c/fair-class paths.
 */
int main(void)
{
    struct kt_task *victim;
    uint32_t p;

    init_idle(&idle0, 0U);
    init_idle(&idle1, 1U);
    init_cpu(0U, &idle0);
    init_cpu(1U, &idle1);
    cbmc_local_cpu = 0U;
    cbmc_balance_kick_count = 0U;
    cbmc_balance_ticks[0] = 5U;
    cbmc_balance_ticks[1] = 10U;

    init_fair(&balance_pinned, 1U, 0U, true);
    init_fair(&balance_free, 2U, 0U, false);
    kt_sched_class_fair.enqueue(&kt_cpus[0], &balance_pinned);
    kt_sched_class_fair.enqueue(&kt_cpus[0], &balance_free);

    __CPROVER_assert(kt_sched_choose_cpu_unpinned() == 1U,
                     "unpinned placement chooses least-loaded CPU");

    /* CPU1 is idle; CPU0 has two fair ready tasks, one pinned and one free. */
    cbmc_local_cpu = 1U;
    __CPROVER_assert(kt_sched_balance_idle(),
                     "idle CPU pulls an unpinned fair victim");
    victim = &balance_free;
    __CPROVER_assert(victim->cpu.affinity == 1U,
                     "idle balance updates victim affinity");
    __CPROVER_assert(victim->sched.on_rq,
                     "idle balance queues victim on target CPU");
    __CPROVER_assert(kt_list_contains(&kt_cpus[1].runq, &victim->links.run),
                     "victim is in target run queue");
    __CPROVER_assert(!kt_list_contains(&kt_cpus[0].runq, &victim->links.run),
                     "victim is removed from source run queue");
    __CPROVER_assert(balance_pinned.cpu.affinity == 0U,
                     "pinned victim remains on source CPU");
    __CPROVER_assert(balance_pinned.sched.on_rq,
                     "pinned task remains queued on source CPU");

    /* Explicit migration of a READY fair task. */
    init_idle(&idle0, 0U);
    init_idle(&idle1, 1U);
    init_cpu(0U, &idle0);
    init_cpu(1U, &idle1);
    cbmc_local_cpu = 0U;
    cbmc_balance_kick_count = 0U;
    init_fair(&migrate_task, 3U, 0U, false);
    kt_sched_class_fair.enqueue(&kt_cpus[0], &migrate_task);
    __CPROVER_assert(kt_task_set_affinity(&migrate_task, 1U),
                     "ready task affinity migration succeeds");
    __CPROVER_assert(migrate_task.cpu.affinity == 1U,
                     "ready migration updates affinity");
    __CPROVER_assert(migrate_task.cpu.pinned,
                     "explicit migration pins task");
    __CPROVER_assert(migrate_task.sched.on_rq,
                     "ready migration re-queues task");
    __CPROVER_assert(kt_list_contains(&kt_cpus[1].runq, &migrate_task.links.run),
                     "migrated ready task is on target queue");
    __CPROVER_assert(!kt_list_contains(&kt_cpus[0].runq, &migrate_task.links.run),
                     "migrated ready task left source queue");
    __CPROVER_assert(cbmc_balance_kick_count >= 1U,
                     "remote migration kicks target CPU");

    /* Migration of a tick-sleeping BLOCKED task rebases its per-CPU deadline. */
    init_idle(&idle0, 0U);
    init_idle(&idle1, 1U);
    init_cpu(0U, &idle0);
    init_cpu(1U, &idle1);
    cbmc_local_cpu = 0U;
    init_fair(&sleeping_task, 4U, 0U, false);
    sleeping_task.state = KT_TASK_STATE_BLOCKED;
    sleeping_task.wait.timed = true;
    sleeping_task.wait.deadline_ticks = 8U;
    kt_list_node_init(&sleeping_task.links.sleep);
    kt_list_insert_last(&kt_cpus[0].sleepq, &sleeping_task.links.sleep);
    cbmc_balance_ticks[0] = 5U;
    cbmc_balance_ticks[1] = 10U;
    __CPROVER_assert(kt_task_set_affinity(&sleeping_task, 1U),
                     "blocked timed task affinity migration succeeds");
    __CPROVER_assert(sleeping_task.cpu.affinity == 1U,
                     "blocked migration updates affinity");
    __CPROVER_assert(sleeping_task.wait.deadline_ticks == 13U,
                     "blocked migration rebases tick deadline");
    __CPROVER_assert(kt_list_contains(&kt_cpus[1].sleepq,
                                      &sleeping_task.links.sleep),
                     "blocked migration moves sleep node");
    __CPROVER_assert(!kt_list_contains(&kt_cpus[0].sleepq,
                                       &sleeping_task.links.sleep),
                     "blocked migration removes source sleep node");

    return 0;
}
