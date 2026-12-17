#include "kt/mutex.h"
#include "kt/host.h"

#include "kt/kernel_port.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/types.h"

void kt_mutex_init(kt_mutex_t *mutex)
{
    if (mutex == NULL)
        kt_host_panic("mutex_init: null mutex");

    kt_spinlock_init(&mutex->lock);
    mutex->owner = NULL;
    kt_list_init(&mutex->waiters);
}

void kt_mutex_lock(kt_mutex_t *mutex)
{
    struct kt_task *cur;
    uint64_t flags;

    if (mutex == NULL)
        kt_host_panic("mutex_lock: null mutex");
    kt_task_assert_can_block("mutex_lock");
    cur = kt_sched_current();

    for (;;) {
        kt_spin_lock_irqsave(&mutex->lock, &flags);

        /* 唤醒路径通常会移除该节点；这里做防御性清理。 */
        if (kt_list_contains(&mutex->waiters, &cur->links.wait))
            kt_list_delete(&mutex->waiters, &cur->links.wait);
        cur->wait.queue = NULL;

        if (mutex->owner == NULL) {
            mutex->owner = cur;
            kt_spin_unlock_irqrestore(&mutex->lock, flags);
            return;
        }
        if (mutex->owner == cur)
            kt_host_panic("mutex_lock: recursive lock by task %u", cur->id);
        if (cur->state != KT_TASK_STATE_RUNNING)
            kt_host_panic("mutex_lock: task %u is not RUNNING", cur->id);

        kt_task_prepare_block(&mutex->waiters, NULL, false, 0U);
        kt_spin_unlock_irqrestore(&mutex->lock, flags);

        kt_task_block();
    }
}

void kt_mutex_unlock(kt_mutex_t *mutex)
{
    struct kt_task *cur;
    struct kt_task *waiter = NULL;
    kt_list_node_t *node;
    uint64_t flags;

    if (mutex == NULL)
        kt_host_panic("mutex_unlock: null mutex");
    if (kt_port_in_irq_context())
        kt_host_panic("mutex_unlock: called from IRQ context");

    cur = kt_sched_current();
    if (cur == NULL)
        kt_host_panic("mutex_unlock: no current task");

    kt_spin_lock_irqsave(&mutex->lock, &flags);
    if (mutex->owner != cur)
        kt_host_panic("mutex_unlock: task %u does not own mutex", cur->id);

    mutex->owner = NULL;
    if (!kt_list_is_empty(&mutex->waiters)) {
        node = kt_list_delete_first(&mutex->waiters);
        waiter = kt_list_node_parent(node, struct kt_task, links.wait);
        waiter->wait.queue = NULL;
        kt_task_unblock(waiter);
    }
    kt_spin_unlock_irqrestore(&mutex->lock, flags);
}
