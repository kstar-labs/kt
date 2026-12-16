#include "waitqueue.h"

#include "atomic.h"
#include "kernel_cpu.h"
#include "kernel_port.h"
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

bool wait_queue_wait(wait_queue_t *wq, wait_condition_fn cond, void *arg, uint32_t timeout_ticks)
{
    struct cpu *cpu = NULL;
    struct task *cur;
    uint32_t deadline = 0U;
    bool timed;
    uint64_t flags;

    if (wq == NULL || cond == NULL)
        panic("wait_queue_wait: null queue/condition");
    task_assert_can_block("wait_queue_wait");

    cur = sched_current();
    timed = timeout_ticks != 0U;
    if (timed) {
        uint64_t irq_flags = port_irq_save();

        /* 初始 deadline 使用当前 CPU 的 tick 域；迁移后的重基在 wq 锁内完成。 */
        cpu = port_this_cpu();
        deadline = atomic_load_acquire_u32(&cpu->timer_ticks) + timeout_ticks;
        port_irq_restore(irq_flags);
    }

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
        if (timed) {
            struct cpu *now_cpu = port_this_cpu();

            /* 阻塞期间可能已被迁移；在重新入 sleepq 前把剩余时间换算到当前 CPU。 */
            if (now_cpu != cpu) {
                uint32_t old_now = atomic_load_acquire_u32(&cpu->timer_ticks);
                uint32_t remaining = timer_tick_reached(old_now, deadline) ? 0U : deadline - old_now;

                cpu = now_cpu;
                deadline = atomic_load_acquire_u32(&cpu->timer_ticks) + remaining;
            }
            if (timer_tick_reached(atomic_load_acquire_u32(&cpu->timer_ticks), deadline)) {
                spin_unlock_irqrestore(&wq->lock, flags);
                return false;
            }
        }
        if (cur->state != TASK_STATE_RUNNING)
            panic("wait_queue_wait: task %u is not RUNNING", cur->id);

        task_prepare_block(&wq->waiters, wq, timed, deadline);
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
    /*
     * 超时唤醒不获取 wait 队列锁，所以已超时、已经 READY 的等待者会暂时
     * 残留节点。signal_one 不能把它的移除误算成一次有效唤醒，否则后面的
     * 真实等待者会丢失这次 signal；跳过 stale 节点直到真正唤醒一个任务。
     */
    while (!list_is_empty(&wq->waiters)) {
        list_node_t *node = list_delete_first(&wq->waiters);
        struct task *waiter = list_node_parent(node, struct task, links.wait);

        waiter->wait.queue = NULL;
        if (task_unblock(waiter))
            return;
    }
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
