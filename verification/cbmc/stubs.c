#include "kt/host.h"
#include "kt/kernel_cpu.h"
#include "kt/kernel_port.h"
#include "kt/sched.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"
#include "kt/waitqueue.h"

/*
 * CBMC harness stubs for the non-blocking lock paths.
 *
 * These stubs intentionally do not model the scheduler or interrupt delivery;
 * the TLA+ models cover those interleavings. The C harness focuses on state
 * transitions and boundary conditions in the lock modules themselves.
 */

struct kt_cpu cbmc_cpu;
struct kt_task cbmc_current_task;
struct kt_task *cbmc_current = &cbmc_current_task;
static struct kt_task cbmc_idle_task;
uint32_t cbmc_unblock_count;
void (*cbmc_block_hook)(void);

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
    return 1U; /* bit 0 denotes that local interrupts are enabled */
}

bool kt_port_irq_flags_enabled(uint64_t flags)
{
    return (flags & 1U) != 0U;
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
    return &cbmc_cpu;
}

void kt_task_assert_can_block(const char *who)
{
    (void)who;
}

struct kt_task *kt_sched_current(void)
{
    return cbmc_current;
}

void kt_task_prepare_block(kt_list_t *wait_list, struct kt_wait_queue *wq,
                           bool timed, uint32_t deadline)
{
    struct kt_task *cur = cbmc_current;

    cur->state = KT_TASK_STATE_BLOCKED;
    cur->wait.queue = wq;
    cur->wait.timed = timed;
    cur->wait.deadline_ticks = timed ? deadline : 0U;
    kt_list_node_init(&cur->links.wait);
    kt_list_insert_last(wait_list, &cur->links.wait);
}

void kt_task_block(void)
{
    void (*hook)(void) = cbmc_block_hook;

    /* A harness hook simulates the peer wakeup that makes the blocking
       operation runnable again. Real scheduler behavior is covered by the
       TLA+ models and other CBMC harnesses. */
    cbmc_block_hook = NULL;
    if (hook != NULL)
        hook();
}

bool kt_task_unblock(struct kt_task *task)
{
    if (task != NULL)
        task->state = KT_TASK_STATE_READY;
    cbmc_unblock_count++;
    return true;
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

uint32_t kt_timer_ticks_current(void)
{
    return 0U;
}

uint32_t kt_timer_ticks_of(uint32_t cpu_index)
{
    (void)cpu_index;
    return 0U;
}
