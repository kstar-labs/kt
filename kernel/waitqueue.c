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

        /*
         * 超时唤醒会保留等待者节点（tick 路径从不获取等待队列锁）；信号
         * 唤醒则会移除它。在再次检查条件之前，无条件清理任何残留节点。
         */
        if (list_contains(&wq->waiters, &cur->links.wait))
            list_delete(&wq->waiters, &cur->links.wait);
        cur->wait.queue = NULL;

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

        task_prepare_block(&wq->waiters, wq, timed, deadline);
        spin_unlock_irqrestore(&wq->lock, flags);

        task_block();

        /*
         * 被阻塞的定时等待者可能被迁移到另一个 CPU（显式调用
         * task_set_affinity() 或唤醒时的放置选择）。task_set_affinity() 会
         * 把 sleepq 的 deadline 换算到目标 CPU 的 tick 域，但本循环也持有
         * 一个局部绝对 deadline。在重新检查条件或再次睡眠之前，必须先换算
         * 这个局部值；否则一次虚假唤醒会让新 CPU 的 sleepq 继续持有一个
         * 来自旧 CPU tick 域的绝对 deadline。
         */
        if (timed) {
            struct cpu *new_cpu = this_cpu();

            if (new_cpu != cpu) {
                uint32_t old_now =
                    atomic_load_acquire_u32(&cpu->timer_ticks);
                uint32_t remaining = timer_tick_reached(old_now, deadline)
                                         ? 0U : deadline - old_now;

                cpu = new_cpu;
                deadline = atomic_load_acquire_u32(&cpu->timer_ticks) +
                           remaining;
            }
        } else {
            cpu = this_cpu();
        }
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

    waiter = list_node_parent(node, struct task, links.wait);
    waiter->wait.queue = NULL;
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
