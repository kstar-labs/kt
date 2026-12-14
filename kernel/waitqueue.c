#include "waitqueue.h"

#include "atomic.h"
#include "cpu.h"
#include "list.h"
#include "panic.h"
#include "sched.h"
#include "task.h"
#include "timer.h"
#include "types.h"

void wait_queue_init(wait_queue_t *wq)
{
    if (wq == NULL)
        panic("wait_queue_init: null queue");

    spinlock_init(&wq->lock);
    list_init(&wq->waiters);
}

bool wait_queue_wait(wait_queue_t *wq, wait_condition_fn cond, void *arg,
                     uint32_t timeout_ticks)
{
    struct cpu *cpu;
    struct task *cur;
    uint32_t deadline = 0U;
    bool timed;
    uint64_t flags;

    if (wq == NULL || cond == NULL)
        panic("wait_queue_wait: null queue/condition");
    task_assert_can_block("wait_queue_wait");

    cpu = this_cpu();
    cur = sched_current();
    timed = timeout_ticks != 0U;
    if (timed)
        deadline = atomic_load_acquire_u32(&cpu->timer_ticks) + timeout_ticks;

    for (;;) {
        spin_lock_irqsave(&wq->lock, &flags);

        if (cond(arg)) {
            spin_unlock_irqrestore(&wq->lock, flags);
            return true;
        }
        if (timed &&
            timer_tick_reached(atomic_load_acquire_u32(&cpu->timer_ticks),
                               deadline)) {
            spin_unlock_irqrestore(&wq->lock, flags);
            return false;
        }
        if (cur->state != TASK_STATE_RUNNING)
            panic("wait_queue_wait: task %u is not RUNNING", cur->id);
        if (cur->wait_queue != NULL ||
            list_contains(&wq->waiters, &cur->wait_node))
            panic("wait_queue_wait: task %u already waiting", cur->id);

        cur->state = TASK_STATE_BLOCKED;
        cur->wake_pending = false;
        cur->wait_queue = wq;
        cur->wait_timed = timed;
        cur->wait_deadline = deadline;
        list_insert_last(&wq->waiters, &cur->wait_node);
        spin_unlock_irqrestore(&wq->lock, flags);

        task_block();
    }
}

void wait_queue_update(wait_queue_t *wq, wait_update_fn update, void *arg)
{
    uint64_t flags;

    if (wq == NULL)
        panic("wait_queue_update: null queue");
    spin_lock_irqsave(&wq->lock, &flags);
    if (update != NULL)
        update(arg);
    spin_unlock_irqrestore(&wq->lock, flags);
}

static void wait_queue_wake_one_locked(wait_queue_t *wq)
{
    list_node_t *node;
    struct task *waiter;

    node = list_delete_first(&wq->waiters);
    if (node == NULL)
        return;

    waiter = list_node_parent(node, struct task, wait_node);
    waiter->wait_queue = NULL;
    waiter->wait_timed = false;
    waiter->wait_deadline = 0U;
    task_unblock(waiter);
}

void wait_queue_wake_one(wait_queue_t *wq)
{
    uint64_t flags;

    if (wq == NULL)
        panic("wait_queue_wake_one: null queue");
    spin_lock_irqsave(&wq->lock, &flags);
    wait_queue_wake_one_locked(wq);
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_wake_all(wait_queue_t *wq)
{
    uint64_t flags;

    if (wq == NULL)
        panic("wait_queue_wake_all: null queue");
    spin_lock_irqsave(&wq->lock, &flags);
    while (!list_is_empty(&wq->waiters))
        wait_queue_wake_one_locked(wq);
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_signal_one(wait_queue_t *wq, wait_update_fn update, void *arg)
{
    uint64_t flags;

    if (wq == NULL)
        panic("wait_queue_signal_one: null queue");
    spin_lock_irqsave(&wq->lock, &flags);
    if (update != NULL)
        update(arg);
    if (!list_is_empty(&wq->waiters))
        wait_queue_wake_one_locked(wq);
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_signal_all(wait_queue_t *wq, wait_update_fn update, void *arg)
{
    uint64_t flags;

    if (wq == NULL)
        panic("wait_queue_signal_all: null queue");
    spin_lock_irqsave(&wq->lock, &flags);
    if (update != NULL)
        update(arg);
    while (!list_is_empty(&wq->waiters))
        wait_queue_wake_one_locked(wq);
    spin_unlock_irqrestore(&wq->lock, flags);
}

void wait_queue_detach_waiter(struct task *task)
{
    struct wait_queue *wq;
    uint64_t flags;

    if (task == NULL)
        panic("wait_queue_detach_waiter: null task");
    wq = task->wait_queue;
    if (wq == NULL) {
        task->wait_timed = false;
        task->wait_deadline = 0U;
        return;
    }

    spin_lock_irqsave(&wq->lock, &flags);
    if (task->wait_queue == wq) {
        if (list_contains(&wq->waiters, &task->wait_node))
            list_delete(&wq->waiters, &task->wait_node);
        task->wait_queue = NULL;
    }
    task->wait_timed = false;
    task->wait_deadline = 0U;
    spin_unlock_irqrestore(&wq->lock, flags);
}
