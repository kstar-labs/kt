#include "kt/host.h"
#include "kt/kernel_cpu.h"
#include "kt/kernel_port.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/types.h"
#include "kt/waitqueue.h"

/*
 * Task CBMC stubs. kt_task_assert_can_block(), kt_task_prepare_block(),
 * kt_task_block() and kt_task_unblock() intentionally stay in task.c because
 * this harness exercises those paths. The port/current setup below gives
 * the real context checks a valid RUNNING non-idle current task.
 */

struct kt_cpu cbmc_cpu;
struct kt_task cbmc_current_task;
struct kt_task cbmc_idle_task;

const struct kt_sched_class kt_sched_class_idle = { .name = "idle" };
const struct kt_sched_class kt_sched_class_fair = { .name = "fair" };
const struct kt_sched_class kt_sched_class_rt = { .name = "rt" };

KT_NORETURN void kt_host_panic(const char *fmt, ...)
{
    (void)fmt;
    __CPROVER_assert(0, "kt_host_panic");
    for (;;) {
    }
}

void kt_spinlock_init(kt_spinlock_t *lock)
{
    lock->lock = 0U;
}

void kt_spin_lock(kt_spinlock_t *lock)
{
    lock->lock = 1U;
}

void kt_spin_unlock(kt_spinlock_t *lock)
{
    lock->lock = 0U;
}

void kt_spin_lock_irqsave(kt_spinlock_t *lock, uint64_t *flags)
{
    *flags = 1U;
    lock->lock = 1U;
}

void kt_spin_unlock_irqrestore(kt_spinlock_t *lock, uint64_t flags)
{
    (void)flags;
    lock->lock = 0U;
}

uint64_t kt_port_irq_save(void)
{
    return 1U;
}

void kt_port_irq_restore(uint64_t flags)
{
    (void)flags;
}

bool kt_port_irq_enabled(void)
{
    return false;
}

bool kt_port_irq_flags_enabled(uint64_t flags)
{
    return (flags & 1U) != 0U;
}

bool kt_port_in_irq_context(void)
{
    return false;
}

struct kt_cpu *kt_port_this_cpu(void)
{
    return &cbmc_cpu;
}

void kt_port_task_init_context(struct kt_task *task)
{
    task->sp = 1U;
}

void kt_task_ext_init_kthread(struct kt_kthread_ext *ext)
{
    (void)ext;
}

struct kt_task *kt_sched_current(void)
{
    return &cbmc_current_task;
}

bool kt_wait_queue_wait(kt_wait_queue_t *wq, kt_wait_condition_fn cond,
                        void *arg, uint32_t timeout_ticks)
{
    (void)wq;
    (void)cond;
    (void)arg;
    (void)timeout_ticks;
    return true;
}

void (*cbmc_schedule_hook)(void);

void kt_sched_schedule(void)
{
    void (*hook)(void) = cbmc_schedule_hook;

    if (hook != NULL)
        hook();
    /* kt_task_exit() must never resume after scheduling away. */
    __CPROVER_assume(0);
}
