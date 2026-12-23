#include "kt/completion.h"
#include "kt/host.h"

#include "kt/kernel_cpu.h"
#include "kt/kernel_port.h"
#include "kt/sched.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"

static void completion_wake_one_locked(kt_completion_t *completion)
{
    while (!kt_list_is_empty(&completion->waiters)) {
        kt_list_node_t *node = kt_list_delete_first(&completion->waiters);
        struct kt_task *waiter =
            kt_list_node_parent(node, struct kt_task, links.wait);

        waiter->wait.queue = NULL;
        if (kt_task_unblock(waiter))
            return;
    }
}

void kt_completion_init(kt_completion_t *completion)
{
    if (completion == NULL)
        kt_host_panic("completion_init: null completion");

    kt_spinlock_init(&completion->lock);
    kt_list_init(&completion->waiters);
    completion->done = 0U;
    completion->all_done = false;
}

bool kt_completion_done(kt_completion_t *completion)
{
    uint64_t flags;
    bool done;

    if (completion == NULL)
        kt_host_panic("completion_done: null completion");

    kt_spin_lock_irqsave(&completion->lock, &flags);
    done = completion->all_done || completion->done != 0U;
    kt_spin_unlock_irqrestore(&completion->lock, flags);
    return done;
}

void kt_completion_complete(kt_completion_t *completion)
{
    uint64_t flags;

    if (completion == NULL)
        kt_host_panic("completion_complete: null completion");

    kt_spin_lock_irqsave(&completion->lock, &flags);
    if (!completion->all_done) {
        if (completion->done == 0xFFFFFFFFU)
            kt_host_panic("completion_complete: done count overflow");
        completion->done++;
        completion_wake_one_locked(completion);
    }
    kt_spin_unlock_irqrestore(&completion->lock, flags);
}

void kt_completion_complete_all(kt_completion_t *completion)
{
    uint64_t flags;

    if (completion == NULL)
        kt_host_panic("completion_complete_all: null completion");

    kt_spin_lock_irqsave(&completion->lock, &flags);
    if (!completion->all_done) {
        completion->all_done = true;
        while (!kt_list_is_empty(&completion->waiters)) {
            kt_list_node_t *node = kt_list_delete_first(&completion->waiters);
            struct kt_task *waiter =
                kt_list_node_parent(node, struct kt_task, links.wait);

            waiter->wait.queue = NULL;
            (void)kt_task_unblock(waiter);
        }
    }
    kt_spin_unlock_irqrestore(&completion->lock, flags);
}

bool kt_completion_try_wait(kt_completion_t *completion)
{
    uint64_t flags;
    bool ok = false;

    if (completion == NULL)
        kt_host_panic("completion_try_wait: null completion");

    kt_spin_lock_irqsave(&completion->lock, &flags);
    if (completion->all_done) {
        ok = true;
    } else if (completion->done != 0U) {
        completion->done--;
        ok = true;
    }
    kt_spin_unlock_irqrestore(&completion->lock, flags);
    return ok;
}

bool kt_completion_wait_timeout(kt_completion_t *completion,
                               uint32_t timeout_ticks)
{
    struct kt_cpu *cpu = NULL;
    struct kt_task *cur;
    uint32_t deadline = 0U;
    bool timed;
    uint64_t flags;

    if (completion == NULL)
        kt_host_panic("completion_wait: null completion");

    kt_task_assert_can_block("completion_wait");
    cur = kt_sched_current();
    timed = timeout_ticks != 0U;
    if (timed) {
        uint64_t irq_flags = kt_port_irq_save();

        cpu = kt_port_this_cpu();
        deadline = kt_timer_ticks_current() + timeout_ticks;
        kt_port_irq_restore(irq_flags);
    }

    for (;;) {
        kt_spin_lock_irqsave(&completion->lock, &flags);

        /*
         * 超时唤醒会保留等待者节点；信号唤醒会移除它。在检查状态前
         * 无条件清理残留节点，避免把本次唤醒误当成仍在等待。
         */
        if (kt_list_contains(&completion->waiters, &cur->links.wait))
            kt_list_delete(&completion->waiters, &cur->links.wait);
        cur->wait.queue = NULL;

        if (completion->all_done) {
            kt_spin_unlock_irqrestore(&completion->lock, flags);
            return true;
        }
        if (completion->done != 0U) {
            completion->done--;
            kt_spin_unlock_irqrestore(&completion->lock, flags);
            return true;
        }

        if (timed) {
            struct kt_cpu *now_cpu = kt_port_this_cpu();

            if (now_cpu != cpu) {
                uint32_t old_now = kt_timer_ticks_of(cpu->cpu_index);
                uint32_t remaining =
                    kt_timer_tick_reached(old_now, deadline)
                        ? 0U
                        : deadline - old_now;

                cpu = now_cpu;
                deadline = kt_timer_ticks_current() + remaining;
            }
            if (kt_timer_tick_reached(kt_timer_ticks_current(), deadline)) {
                kt_spin_unlock_irqrestore(&completion->lock, flags);
                return false;
            }
        }

        if (cur->state != KT_TASK_STATE_RUNNING)
            kt_host_panic("completion_wait: task %u is not RUNNING", cur->id);

        kt_task_prepare_block(&completion->waiters, NULL, timed, deadline);
        kt_spin_unlock_irqrestore(&completion->lock, flags);

        kt_task_block();
    }
}

void kt_completion_wait(kt_completion_t *completion)
{
    (void)kt_completion_wait_timeout(completion, 0U);
}
