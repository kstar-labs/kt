#include "mutex.h"

#include "cpu.h"
#include "panic.h"
#include "sched.h"
#include "task.h"
#include "trap.h"
#include "types.h"

void mutex_init(mutex_t *mutex)
{
    if (mutex == NULL)
        panic("mutex_init: null mutex");

    spinlock_init(&mutex->lock);
    mutex->owner = NULL;
    list_init(&mutex->waiters);
}

void mutex_lock(mutex_t *mutex)
{
    struct task *cur;
    uint64_t flags;

    if (mutex == NULL)
        panic("mutex_lock: null mutex");
    task_assert_can_block("mutex_lock");
    cur = sched_current();

    for (;;) {
        spin_lock_irqsave(&mutex->lock, &flags);

        if (mutex->owner == NULL) {
            mutex->owner = cur;
            spin_unlock_irqrestore(&mutex->lock, flags);
            return;
        }
        if (mutex->owner == cur)
            panic("mutex_lock: recursive lock by task %u", cur->id);
        if (cur->state != TASK_STATE_RUNNING)
            panic("mutex_lock: task %u is not RUNNING", cur->id);
        if (cur->wait_queue != NULL ||
            list_contains(&mutex->waiters, &cur->wait_node))
            panic("mutex_lock: task %u already waiting", cur->id);

        cur->state = TASK_STATE_BLOCKED;
        cur->wake_pending = false;
        /* A mutex wait has no tick timeout and is not a generic wait queue. */
        cur->wait_queue = NULL;
        cur->wait_timed = false;
        cur->wait_deadline = 0U;
        list_insert_last(&mutex->waiters, &cur->wait_node);
        spin_unlock_irqrestore(&mutex->lock, flags);

        task_block();
    }
}

void mutex_unlock(mutex_t *mutex)
{
    struct task *cur;
    struct task *waiter = NULL;
    list_node_t *node;
    uint64_t flags;

    if (mutex == NULL)
        panic("mutex_unlock: null mutex");
    if (in_irq_context())
        panic("mutex_unlock: called from IRQ context");

    cur = sched_current();
    if (cur == NULL)
        panic("mutex_unlock: no current task");

    spin_lock_irqsave(&mutex->lock, &flags);
    if (mutex->owner != cur)
        panic("mutex_unlock: task %u does not own mutex", cur->id);

    mutex->owner = NULL;
    if (!list_is_empty(&mutex->waiters)) {
        node = list_delete_first(&mutex->waiters);
        waiter = list_node_parent(node, struct task, wait_node);
        waiter->wait_queue = NULL;
        waiter->wait_timed = false;
        waiter->wait_deadline = 0U;
        task_unblock(waiter);
    }
    spin_unlock_irqrestore(&mutex->lock, flags);
}
