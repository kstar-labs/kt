#include "kt/sem.h"
#include "kt/host.h"

#include "kt/kernel_cpu.h"
#include "kt/kernel_port.h"
#include "kt/sched.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"

static void sem_wake_one_locked(kt_sem_t *sem)
{
    while (!kt_list_is_empty(&sem->waiters)) {
        kt_list_node_t *node = kt_list_delete_first(&sem->waiters);
        struct kt_task *waiter =
            kt_list_node_parent(node, struct kt_task, links.wait);

        waiter->wait.queue = NULL;
        if (kt_task_unblock(waiter))
            return;
    }
}

void kt_sem_init(kt_sem_t *sem, uint32_t initial_count)
{
    if (sem == NULL)
        kt_host_panic("sem_init: null semaphore");

    kt_spinlock_init(&sem->lock);
    kt_list_init(&sem->waiters);
    sem->count = initial_count;
}

void kt_sem_up(kt_sem_t *sem)
{
    uint64_t flags;

    if (sem == NULL)
        kt_host_panic("sem_up: null semaphore");

    kt_spin_lock_irqsave(&sem->lock, &flags);
    if (sem->count == 0xFFFFFFFFU)
        kt_host_panic("sem_up: count overflow");
    sem->count++;
    sem_wake_one_locked(sem);
    kt_spin_unlock_irqrestore(&sem->lock, flags);
}

bool kt_sem_trydown(kt_sem_t *sem)
{
    uint64_t flags;
    bool ok = false;

    if (sem == NULL)
        kt_host_panic("sem_trydown: null semaphore");

    kt_spin_lock_irqsave(&sem->lock, &flags);
    if (sem->count != 0U) {
        sem->count--;
        ok = true;
    }
    kt_spin_unlock_irqrestore(&sem->lock, flags);
    return ok;
}

bool kt_sem_down_timeout(kt_sem_t *sem, uint32_t timeout_ticks)
{
    struct kt_cpu *cpu = NULL;
    struct kt_task *cur;
    uint32_t deadline = 0U;
    bool timed;
    uint64_t flags;

    if (sem == NULL)
        kt_host_panic("sem_down: null semaphore");

    kt_task_assert_can_block("sem_down");
    cur = kt_sched_current();
    timed = timeout_ticks != 0U;
    if (timed) {
        uint64_t irq_flags = kt_port_irq_save();

        cpu = kt_port_this_cpu();
        deadline = kt_timer_ticks_current() + timeout_ticks;
        kt_port_irq_restore(irq_flags);
    }

    for (;;) {
        kt_spin_lock_irqsave(&sem->lock, &flags);

        if (kt_list_contains(&sem->waiters, &cur->links.wait))
            kt_list_delete(&sem->waiters, &cur->links.wait);
        cur->wait.queue = NULL;

        if (sem->count != 0U) {
            sem->count--;
            kt_spin_unlock_irqrestore(&sem->lock, flags);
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
                kt_spin_unlock_irqrestore(&sem->lock, flags);
                return false;
            }
        }

        if (cur->state != KT_TASK_STATE_RUNNING)
            kt_host_panic("sem_down: task %u is not RUNNING", cur->id);

        kt_task_prepare_block(&sem->waiters, NULL, timed, deadline);
        kt_spin_unlock_irqrestore(&sem->lock, flags);

        kt_task_block();
    }
}

void kt_sem_down(kt_sem_t *sem)
{
    (void)kt_sem_down_timeout(sem, 0U);
}
