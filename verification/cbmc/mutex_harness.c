#include "kt/mutex.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/types.h"

extern struct kt_task cbmc_wq_current_task;
extern struct kt_task *cbmc_wq_current;
extern uint32_t cbmc_wq_unblock_count;
extern void (*cbmc_wq_block_hook)(void);

static kt_mutex_t *cbmc_mutex_target;
static struct kt_task *cbmc_owner_task;
static struct kt_task *cbmc_waiter_task;

static void release_owner_from_hook(void)
{
    cbmc_wq_current = cbmc_owner_task;
    kt_mutex_unlock(cbmc_mutex_target);
    cbmc_wq_current = cbmc_waiter_task;
}

/*
 * CBMC harness for the real mutex.c.
 *
 * It checks a free acquire/release, FIFO wake-one on unlock, and the blocking
 * acquire loop with a harness hook that simulates the current owner releasing
 * the mutex and waking the blocked task.
 */
int main(void)
{
    kt_mutex_t mutex;
    static struct kt_task waiter1;
    static struct kt_task waiter2;

    cbmc_wq_current = &cbmc_wq_current_task;
    cbmc_wq_current_task.id = 99U;
    cbmc_wq_current_task.state = KT_TASK_STATE_READY;

    kt_mutex_init(&mutex);
    __CPROVER_assert(mutex.owner == NULL, "mutex init has no owner");
    __CPROVER_assert(mutex.waiters.count == 0, "mutex init waiters empty");
    __CPROVER_assert(mutex.lock.lock == 0U, "mutex lock initialized");

    kt_mutex_lock(&mutex);
    __CPROVER_assert(mutex.owner == &cbmc_wq_current_task,
                     "free mutex is owned by current task");
    kt_mutex_unlock(&mutex);
    __CPROVER_assert(mutex.owner == NULL, "unlock clears owner");

    /* FIFO unlock wake-one. */
    kt_mutex_init(&mutex);
    mutex.owner = &cbmc_wq_current_task;
    cbmc_wq_current = &cbmc_wq_current_task;
    cbmc_wq_current_task.state = KT_TASK_STATE_READY;
    waiter1.id = 1U;
    waiter1.state = KT_TASK_STATE_BLOCKED;
    waiter2.id = 2U;
    waiter2.state = KT_TASK_STATE_BLOCKED;
    kt_list_node_init(&waiter1.links.wait);
    kt_list_node_init(&waiter2.links.wait);
    kt_list_insert_last(&mutex.waiters, &waiter1.links.wait);
    kt_list_insert_last(&mutex.waiters, &waiter2.links.wait);
    cbmc_wq_unblock_count = 0U;
    kt_mutex_unlock(&mutex);
    __CPROVER_assert(mutex.owner == NULL, "unlock removes owner");
    __CPROVER_assert(cbmc_wq_unblock_count == 1U,
                     "unlock wakes exactly one waiter");
    __CPROVER_assert(waiter1.state == KT_TASK_STATE_READY,
                     "FIFO first waiter is woken");
    __CPROVER_assert(waiter2.state == KT_TASK_STATE_BLOCKED,
                     "second waiter remains blocked");
    __CPROVER_assert(mutex.waiters.count == 1,
                     "second waiter remains queued");

    /* Blocking acquire loop: owner releases from the block hook. */
    kt_mutex_init(&mutex);
    cbmc_owner_task = &cbmc_wq_current_task;
    cbmc_owner_task->id = 10U;
    cbmc_owner_task->state = KT_TASK_STATE_READY;
    cbmc_waiter_task = &waiter1;
    cbmc_waiter_task->id = 11U;
    cbmc_waiter_task->state = KT_TASK_STATE_RUNNING;
    kt_list_node_init(&cbmc_waiter_task->links.wait);
    mutex.owner = cbmc_owner_task;
    cbmc_wq_current = cbmc_waiter_task;
    cbmc_mutex_target = &mutex;
    cbmc_wq_block_hook = release_owner_from_hook;
    cbmc_wq_unblock_count = 0U;
    kt_mutex_lock(&mutex);
    __CPROVER_assert(mutex.owner == cbmc_waiter_task,
                     "blocked waiter acquires after owner unlock");
    __CPROVER_assert(cbmc_wq_unblock_count == 1U,
                     "owner unlock wakes blocked waiter");
    __CPROVER_assert(mutex.waiters.count == 0,
                     "blocked waiter removed from queue");

    return 0;
}
