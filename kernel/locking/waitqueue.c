#include "kt/waitqueue.h"
#include "kt/host.h"

#include "kt/atomic.h"
#include "kt/kernel_cpu.h"
#include "kt/kernel_port.h"
#include "kt/list.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"

void kt_wait_queue_init(kt_wait_queue_t *wq)
{
    if (wq == NULL)
        kt_host_panic("wait_queue_init: null queue");

    kt_spinlock_init(&wq->lock);
    kt_list_init(&wq->waiters);
}

bool kt_wait_queue_wait(kt_wait_queue_t *wq, kt_wait_condition_fn cond, void *arg, uint32_t timeout_ticks)
{
    struct kt_cpu *cpu = NULL;
    struct kt_task *cur;
    uint32_t deadline = 0U;
    bool timed;
    uint64_t flags;

    if (wq == NULL || cond == NULL)
        kt_host_panic("wait_queue_wait: null queue/condition");
    kt_task_assert_can_block("wait_queue_wait");

    cur = kt_sched_current();
    timed = timeout_ticks != 0U;
    if (timed) {
        uint64_t irq_flags = kt_port_irq_save();

        /* 初始 deadline 使用当前 CPU 的 tick 域；迁移后的重基在 wq 锁内完成。 */
        cpu = kt_port_this_cpu();
        deadline = kt_timer_ticks_current() + timeout_ticks;
        kt_port_irq_restore(irq_flags);
    }

    for (;;) {
        kt_spin_lock_irqsave(&wq->lock, &flags);

        /*
         * 超时唤醒会保留等待者节点（tick 路径从不获取等待队列锁）；信号
         * 唤醒则会移除它。在再次检查条件之前，无条件清理任何残留节点。
         */
        if (kt_list_contains(&wq->waiters, &cur->links.wait))
            kt_list_delete(&wq->waiters, &cur->links.wait);
        cur->wait.queue = NULL;

        if (cond(arg)) {
            kt_spin_unlock_irqrestore(&wq->lock, flags);
            return true;
        }
        if (timed) {
            struct kt_cpu *now_cpu = kt_port_this_cpu();

            /* 阻塞期间可能已被迁移；在重新入 sleepq 前把剩余时间换算到当前 CPU。 */
            if (now_cpu != cpu) {
                uint32_t old_now = kt_timer_ticks_of(cpu->cpu_index);
                uint32_t remaining = kt_timer_tick_reached(old_now, deadline) ? 0U : deadline - old_now;

                cpu = now_cpu;
                deadline = kt_timer_ticks_current() + remaining;
            }
            if (kt_timer_tick_reached(kt_timer_ticks_current(), deadline)) {
                kt_spin_unlock_irqrestore(&wq->lock, flags);
                return false;
            }
        }
        if (cur->state != KT_TASK_STATE_RUNNING)
            kt_host_panic("wait_queue_wait: task %u is not RUNNING", cur->id);

        kt_task_prepare_block(&wq->waiters, wq, timed, deadline);
        kt_spin_unlock_irqrestore(&wq->lock, flags);

        kt_task_block();
    }
}

void kt_wait_queue_update(kt_wait_queue_t *wq, kt_wait_update_fn update, void *arg)
{
    uint64_t flags;

    if (wq == NULL)
        kt_host_panic("wait_queue_update: null queue");
    kt_spin_lock_irqsave(&wq->lock, &flags);
    if (update != NULL)
        update(arg);
    kt_spin_unlock_irqrestore(&wq->lock, flags);
}

static void wait_queue_wake_one_locked(kt_wait_queue_t *wq)
{
    /*
     * 超时唤醒不获取 wait 队列锁，所以已超时、已经 READY 的等待者会暂时
     * 残留节点。signal_one 不能把它的移除误算成一次有效唤醒，否则后面的
     * 真实等待者会丢失这次 signal；跳过 stale 节点直到真正唤醒一个任务。
     */
    while (!kt_list_is_empty(&wq->waiters)) {
        kt_list_node_t *node = kt_list_delete_first(&wq->waiters);
        struct kt_task *waiter = kt_list_node_parent(node, struct kt_task, links.wait);

        waiter->wait.queue = NULL;
        if (kt_task_unblock(waiter))
            return;
    }
}

void kt_wait_queue_wake_one(kt_wait_queue_t *wq)
{
    uint64_t flags;

    if (wq == NULL)
        kt_host_panic("wait_queue_wake_one: null queue");
    kt_spin_lock_irqsave(&wq->lock, &flags);
    wait_queue_wake_one_locked(wq);
    kt_spin_unlock_irqrestore(&wq->lock, flags);
}

void kt_wait_queue_wake_all(kt_wait_queue_t *wq)
{
    uint64_t flags;

    if (wq == NULL)
        kt_host_panic("wait_queue_wake_all: null queue");
    kt_spin_lock_irqsave(&wq->lock, &flags);
    while (!kt_list_is_empty(&wq->waiters))
        wait_queue_wake_one_locked(wq);
    kt_spin_unlock_irqrestore(&wq->lock, flags);
}

void kt_wait_queue_signal_one(kt_wait_queue_t *wq, kt_wait_update_fn update, void *arg)
{
    uint64_t flags;

    if (wq == NULL)
        kt_host_panic("wait_queue_signal_one: null queue");
    kt_spin_lock_irqsave(&wq->lock, &flags);
    if (update != NULL)
        update(arg);
    if (!kt_list_is_empty(&wq->waiters))
        wait_queue_wake_one_locked(wq);
    kt_spin_unlock_irqrestore(&wq->lock, flags);
}

void kt_wait_queue_signal_all(kt_wait_queue_t *wq, kt_wait_update_fn update, void *arg)
{
    uint64_t flags;

    if (wq == NULL)
        kt_host_panic("wait_queue_signal_all: null queue");
    kt_spin_lock_irqsave(&wq->lock, &flags);
    if (update != NULL)
        update(arg);
    while (!kt_list_is_empty(&wq->waiters))
        wait_queue_wake_one_locked(wq);
    kt_spin_unlock_irqrestore(&wq->lock, flags);
}
