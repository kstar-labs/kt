#include "kt/host.h"
#include "kt/sched.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/types.h"

struct kt_task cbmc_rtm_current_task;
struct kt_task *cbmc_rtm_current = &cbmc_rtm_current_task;
uint32_t cbmc_rtm_unblock_count;
void (*cbmc_rtm_block_hook)(void);

KT_NORETURN void kt_host_panic(const char *fmt, ...)
{
    (void)fmt;
    __CPROVER_assert(0, "kt_host_panic");
    for (;;) {
    }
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

bool kt_port_in_irq_context(void)
{
    return false;
}

void kt_task_assert_can_block(const char *who)
{
    (void)who;
}

struct kt_task *kt_sched_current(void)
{
    return cbmc_rtm_current;
}

void kt_sched_set_pi_boost(struct kt_task *task, uint8_t priority)
{
    task->pi.priority = priority;
}

void kt_task_prepare_block(kt_list_t *wait_list, struct kt_wait_queue *wq,
                           bool timed, uint32_t deadline)
{
    struct kt_task *cur = cbmc_rtm_current;

    cur->state = KT_TASK_STATE_BLOCKED;
    cur->wait.queue = wq;
    cur->wait.timed = timed;
    cur->wait.deadline_ticks = timed ? deadline : 0U;
    kt_list_node_init(&cur->links.wait);
    kt_list_insert_last(wait_list, &cur->links.wait);
}

void kt_task_block(void)
{
    void (*hook)(void) = cbmc_rtm_block_hook;

    cbmc_rtm_block_hook = NULL;
    if (hook != NULL)
        hook();
}

bool kt_task_unblock(struct kt_task *task)
{
    if (task != NULL && task->state == KT_TASK_STATE_BLOCKED) {
        task->state = KT_TASK_STATE_READY;
        cbmc_rtm_unblock_count++;
        return true;
    }
    return false;
}
