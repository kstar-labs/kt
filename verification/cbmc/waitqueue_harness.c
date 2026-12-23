#include "kt/kernel_cpu.h"
#include "kt/list.h"
#include "kt/task.h"
#include "kt/types.h"
#include "kt/waitqueue.h"

extern struct kt_cpu cbmc_wq_cpu;
extern struct kt_task cbmc_wq_current_task;
extern struct kt_task *cbmc_wq_current;
extern uint32_t cbmc_wq_unblock_count;
extern void (*cbmc_wq_block_hook)(void);

static uint32_t cbmc_wq_cond;
static kt_wait_queue_t *cbmc_wq_target;
static struct kt_task *cbmc_wq_blocker;

static bool cond_flag(void *arg)
{
    return *(uint32_t *)arg != 0U;
}

static void set_flag(void *arg)
{
    *(uint32_t *)arg = 1U;
}

static void wake_blocked_waiter(void)
{
    kt_wait_queue_signal_one(cbmc_wq_target, set_flag, &cbmc_wq_cond);
}

/*
 * CBMC harness for the real waitqueue.c.
 *
 * It covers condition checks, condition update, signal-one/signal-all,
 * timeout-stale node skipping, and the blocking wait loop with a harness hook
 * that simulates the peer that makes the condition true and wakes the waiter.
 */
int main(void)
{
    kt_wait_queue_t wq;
    static struct kt_task blocked1;
    static struct kt_task blocked2;
    static struct kt_task stale;

    cbmc_wq_cpu.cpu_index = 0U;
    cbmc_wq_cpu.current = &cbmc_wq_current_task;
    cbmc_wq_cpu.idle_task = &blocked1;
    cbmc_wq_current = &cbmc_wq_current_task;
    cbmc_wq_current_task.id = 99U;
    cbmc_wq_current_task.state = KT_TASK_STATE_RUNNING;

    kt_wait_queue_init(&wq);
    __CPROVER_assert(wq.waiters.count == 0, "waitqueue init is empty");
    __CPROVER_assert(wq.lock.lock == 0U, "waitqueue lock initialized");

    cbmc_wq_cond = 0U;
    kt_wait_queue_update(&wq, set_flag, &cbmc_wq_cond);
    __CPROVER_assert(cbmc_wq_cond == 1U, "update callback runs under queue lock");

    /* Condition already true: wait returns without sleeping or queueing. */
    __CPROVER_assert(kt_wait_queue_wait(&wq, cond_flag, &cbmc_wq_cond, 0U),
                     "wait with true condition returns immediately");
    __CPROVER_assert(wq.waiters.count == 0,
                     "immediate wait does not queue current task");

    /* Signal-one wakes one of several blocked waiters. */
    blocked1.id = 1U;
    blocked1.state = KT_TASK_STATE_BLOCKED;
    blocked2.id = 2U;
    blocked2.state = KT_TASK_STATE_BLOCKED;
    kt_list_node_init(&blocked1.links.wait);
    kt_list_node_init(&blocked2.links.wait);
    kt_list_insert_last(&wq.waiters, &blocked1.links.wait);
    kt_list_insert_last(&wq.waiters, &blocked2.links.wait);
    cbmc_wq_unblock_count = 0U;
    cbmc_wq_cond = 0U;
    kt_wait_queue_signal_one(&wq, set_flag, &cbmc_wq_cond);
    __CPROVER_assert(cbmc_wq_cond == 1U, "signal_one updates condition");
    __CPROVER_assert(cbmc_wq_unblock_count == 1U,
                     "signal_one wakes exactly one waiter");
    __CPROVER_assert(wq.waiters.count == 1,
                     "signal_one removes one waiter node");

    /* Stale timeout nodes are skipped: the first node is READY but still
       linked; the later BLOCKED waiter must be the one actually woken. */
    kt_wait_queue_init(&wq);
    blocked1.id = 1U;
    blocked1.state = KT_TASK_STATE_READY;
    blocked2.id = 2U;
    blocked2.state = KT_TASK_STATE_BLOCKED;
    kt_list_node_init(&blocked1.links.wait);
    kt_list_node_init(&blocked2.links.wait);
    kt_list_insert_last(&wq.waiters, &blocked1.links.wait);
    kt_list_insert_last(&wq.waiters, &blocked2.links.wait);
    cbmc_wq_unblock_count = 0U;
    kt_wait_queue_wake_one(&wq);
    __CPROVER_assert(wq.waiters.count == 0, "stale and live waiters drained");
    __CPROVER_assert(blocked2.state == KT_TASK_STATE_READY,
                     "blocked waiter behind stale node is woken");
    __CPROVER_assert(cbmc_wq_unblock_count == 1U,
                     "stale node is not counted as a wake");

    /* Blocking wait loop: false condition blocks, peer signal sets condition
       and wakes the current task, then wait rechecks and returns true. */
    kt_wait_queue_init(&wq);
    cbmc_wq_cond = 0U;
    cbmc_wq_current_task.state = KT_TASK_STATE_RUNNING;
    kt_list_node_init(&cbmc_wq_current_task.links.wait);
    cbmc_wq_target = &wq;
    cbmc_wq_blocker = &cbmc_wq_current_task;
    cbmc_wq_block_hook = wake_blocked_waiter;
    cbmc_wq_unblock_count = 0U;
    __CPROVER_assert(kt_wait_queue_wait(&wq, cond_flag, &cbmc_wq_cond, 0U),
                     "blocked wait returns true after peer signal");
    __CPROVER_assert(cbmc_wq_cond == 1U, "peer signal sets condition");
    __CPROVER_assert(cbmc_wq_unblock_count == 1U,
                     "peer signal wakes blocked current task");
    __CPROVER_assert(wq.waiters.count == 0,
                     "woken waiter node is removed");

    /* signal_all wakes every blocked waiter and drains stale nodes. */
    kt_wait_queue_init(&wq);
    blocked1.id = 1U;
    blocked1.state = KT_TASK_STATE_BLOCKED;
    blocked2.id = 2U;
    blocked2.state = KT_TASK_STATE_BLOCKED;
    stale.id = 3U;
    stale.state = KT_TASK_STATE_READY;
    kt_list_node_init(&blocked1.links.wait);
    kt_list_node_init(&blocked2.links.wait);
    kt_list_node_init(&stale.links.wait);
    kt_list_insert_last(&wq.waiters, &blocked1.links.wait);
    kt_list_insert_last(&wq.waiters, &blocked2.links.wait);
    kt_list_insert_last(&wq.waiters, &stale.links.wait);
    cbmc_wq_unblock_count = 0U;
    cbmc_wq_cond = 0U;
    kt_wait_queue_signal_all(&wq, set_flag, &cbmc_wq_cond);
    __CPROVER_assert(cbmc_wq_cond == 1U, "signal_all updates condition");
    __CPROVER_assert(wq.waiters.count == 0, "signal_all drains waiters");
    __CPROVER_assert(blocked1.state == KT_TASK_STATE_READY &&
                     blocked2.state == KT_TASK_STATE_READY,
                     "signal_all wakes both blocked waiters");
    __CPROVER_assert(cbmc_wq_unblock_count == 2U,
                     "signal_all counts only live waiters");

    return 0;
}
