#include "kt/list.h"
#include "kt/rt_mutex.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/types.h"

extern struct kt_task *cbmc_rtm_current;
extern uint32_t cbmc_rtm_unblock_count;
extern void (*cbmc_rtm_block_hook)(void);

static struct kt_task high;
static struct kt_task mid;
static struct kt_task low;
static kt_rt_mutex_t mutex_a;
static kt_rt_mutex_t mutex_b;

static kt_rt_mutex_t *cbmc_rtm_lock_target;
static struct kt_task *cbmc_rtm_owner;
static struct kt_task *cbmc_rtm_waiter;

static void init_task(struct kt_task *task, uint32_t id, uint8_t priority)
{
    task->id = id;
    task->state = KT_TASK_STATE_READY;
    task->sched.policy = KT_TASK_SCHED_FIFO;
    task->sched.rt_priority = priority;
    task->pi.priority = 0U;
    task->pi.waiter_prio = 0U;
    task->pi.blocked_on = NULL;
    task->pi.waiting = 0U;
    kt_list_init(&task->pi.held_locks);
    kt_list_node_init(&task->links.wait);
}

static void release_owner_from_hook(void)
{
    struct kt_task *saved = cbmc_rtm_current;

    cbmc_rtm_current = cbmc_rtm_owner;
    (void)kt_rt_mutex_unlock(cbmc_rtm_lock_target);
    cbmc_rtm_current = saved;
    /* In the real kernel the woken waiter becomes RUNNING after scheduling. */
    saved->state = KT_TASK_STATE_RUNNING;
}

static void inspect_two_level_chain(void)
{
    __CPROVER_assert(cbmc_rtm_current == &high,
                     "two-level chain current task is high");
    __CPROVER_assert(high.pi.blocked_on == &mutex_a,
                     "high task blocked on mutex A");
    __CPROVER_assert(mid.pi.priority == 30U,
                     "medium owner inherited high priority");
    __CPROVER_assert(low.pi.priority == 30U,
                     "low owner inherited through medium task");
    __CPROVER_assert(mid.pi.waiter_prio == 30U,
                     "medium waiter priority updated to effective priority");
    __CPROVER_assert(mutex_b.waiters.count == 1U,
                     "medium task remains queued on mutex B");

    /* The chain observation is the end of this path; the real lock would now
       suspend the high task, which is outside this bounded C harness. */
    __CPROVER_assume(0);
}

/*
 * CBMC harness for the real rt_mutex.c priority-inheritance implementation.
 *
 * It checks free lock/trylock/unlock, a one-level block -> unlock handoff with
 * boost propagation, and a two-level H -> M -> L wait chain where both owners
 * inherit the high-priority waiter's priority.
 */
int main(void)
{
    uint64_t flags;
    uint32_t i = 0U;

    init_task(&high, 1U, 30U);
    init_task(&mid, 2U, 20U);
    init_task(&low, 3U, 10U);

    cbmc_rtm_current = &low;
    low.state = KT_TASK_STATE_RUNNING;
    kt_rt_mutex_init(&mutex_a);
    kt_rt_mutex_init(&mutex_b);
    __CPROVER_assert(mutex_a.owner == NULL, "rt_mutex init has no owner");
    __CPROVER_assert(mutex_a.waiters.count == 0, "rt_mutex init waiters empty");

    __CPROVER_assert(kt_rt_mutex_trylock(&mutex_a), "trylock free mutex");
    __CPROVER_assert(mutex_a.owner == &low, "trylock installs owner");
    __CPROVER_assert(low.pi.held_locks.count == 1, "trylock attaches held lock");
    __CPROVER_assert(kt_rt_mutex_unlock(&mutex_a), "unlock current owner");
    __CPROVER_assert(mutex_a.owner == NULL, "unlock clears owner");
    __CPROVER_assert(low.pi.held_locks.count == 0, "unlock detaches held lock");

    /* One-level PI: low owns A, mid blocks, low inherits mid's priority. */
    cbmc_rtm_current = &low;
    low.state = KT_TASK_STATE_RUNNING;
    kt_rt_mutex_lock(&mutex_a);
    cbmc_rtm_current = &mid;
    mid.state = KT_TASK_STATE_RUNNING;
    cbmc_rtm_lock_target = &mutex_a;
    cbmc_rtm_owner = &low;
    cbmc_rtm_waiter = &mid;
    cbmc_rtm_block_hook = release_owner_from_hook;
    cbmc_rtm_unblock_count = 0U;
    kt_rt_mutex_lock(&mutex_a);
    __CPROVER_assert(mutex_a.owner == &mid,
                     "one-level handoff transfers ownership to waiter");
    __CPROVER_assert(low.pi.priority == 0U,
                     "old owner boost removed after handoff");
    __CPROVER_assert(cbmc_rtm_unblock_count == 1U,
                     "one-level handoff wakes waiter");
    __CPROVER_assert(mid.pi.blocked_on == NULL,
                     "ownership transfer clears blocked_on");

    /* Two-level PI chain: high waits on A->mid, mid waits on B->low. */
    kt_rt_mutex_init(&mutex_a);
    kt_rt_mutex_init(&mutex_b);
    init_task(&high, 1U, 30U);
    init_task(&mid, 2U, 20U);
    init_task(&low, 3U, 10U);
    kt_list_node_init(&mutex_a.held_node);
    kt_list_node_init(&mutex_b.held_node);
    high.state = KT_TASK_STATE_RUNNING;
    high.pi.priority = 0U;
    high.pi.waiter_prio = 0U;
    high.pi.blocked_on = NULL;
    high.pi.waiting = 0U;
    mid.state = KT_TASK_STATE_BLOCKED;
    mid.pi.priority = 0U;
    mid.pi.waiter_prio = 20U;
    mid.pi.blocked_on = &mutex_b;
    mid.pi.waiting = 1U;
    mid.state = KT_TASK_STATE_BLOCKED;
    low.state = KT_TASK_STATE_RUNNING;
    low.pi.priority = 20U;
    low.pi.waiter_prio = 0U;
    low.pi.blocked_on = NULL;
    low.pi.waiting = 0U;

    mutex_a.owner = &mid;
    mutex_b.owner = &low;
    kt_list_node_init(&high.links.wait);
    kt_list_node_init(&mid.links.wait);
    kt_list_insert_last(&mid.pi.held_locks, &mutex_a.held_node);
    kt_list_insert_last(&low.pi.held_locks, &mutex_b.held_node);
    kt_list_insert_last(&mutex_b.waiters, &mid.links.wait);
    cbmc_rtm_current = &high;
    cbmc_rtm_block_hook = inspect_two_level_chain;
    kt_rt_mutex_lock(&mutex_a);

    /* Unreachable: inspect_two_level_chain() ends the bounded path. */
    return 0;
}
