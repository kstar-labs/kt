#include "kt/host.h"
#include "kt/kernel_cpu.h"
#include "kt/kernel_port.h"
#include "kt/sched.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"

/*
 * CBMC harness stubs for the non-blocking lock paths.
 *
 * These stubs intentionally do not model the scheduler or interrupt delivery;
 * the TLA+ models cover those interleavings. The C harness focuses on state
 * transitions and boundary conditions in the lock modules themselves.
 */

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

void kt_spin_lock_irqsave(kt_spinlock_t *lock, uint64_t *flags)
{
    *flags = 0U;
    lock->lock = 1U;
}

void kt_spin_unlock_irqrestore(kt_spinlock_t *lock, uint64_t flags)
{
    (void)flags;
    lock->lock = 0U;
}

uint64_t kt_port_irq_save(void)
{
    return 0U;
}

void kt_port_irq_restore(uint64_t flags)
{
    (void)flags;
}

bool kt_port_in_irq_context(void)
{
    return false;
}

struct kt_cpu *kt_port_this_cpu(void)
{
    return NULL;
}

void kt_task_assert_can_block(const char *who)
{
    (void)who;
}

static struct kt_task cbmc_current_task;

struct kt_task *kt_sched_current(void)
{
    return &cbmc_current_task;
}

void kt_task_prepare_block(kt_list_t *wait_list, struct kt_wait_queue *wq,
                           bool timed, uint32_t deadline)
{
    (void)wait_list;
    (void)wq;
    (void)timed;
    (void)deadline;
}

void kt_task_block(void)
{
}

bool kt_task_unblock(struct kt_task *task)
{
    (void)task;
    return false;
}

uint32_t kt_timer_ticks_current(void)
{
    return 0U;
}

uint32_t kt_timer_ticks_of(uint32_t cpu_index)
{
    (void)cpu_index;
    return 0U;
}
