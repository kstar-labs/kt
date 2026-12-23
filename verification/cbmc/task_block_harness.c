#include "kt/kernel_cpu.h"
#include "kt/task.h"
#include "kt/types.h"
#include "kt/waitqueue.h"

extern struct kt_cpu cbmc_cpu;
extern struct kt_task cbmc_current_task;
extern struct kt_task cbmc_idle_task;

/*
 * CBMC harness for kt_task_prepare_block().
 *
 * kt_task_block() itself is not called: it would enter the real scheduler and
 * suspend the current task. This harness checks the state/list side of
 * blocking, including the optional tick sleep queue.
 */
int main(void)
{
    kt_list_t wait_list;
    kt_wait_queue_t wq;
    uint32_t deadline = 5U;

    cbmc_cpu.cpu_index = 0U;
    cbmc_cpu.current = &cbmc_current_task;
    cbmc_cpu.idle_task = &cbmc_idle_task;
    cbmc_cpu.rq_lock.lock = 0U;
    kt_list_init(&cbmc_cpu.sleepq);
    kt_list_node_init(&cbmc_current_task.links.wait);
    kt_list_node_init(&cbmc_current_task.links.sleep);
    cbmc_current_task.state = KT_TASK_STATE_RUNNING;
    cbmc_current_task.cpu.affinity = 0U;

    kt_list_init(&wait_list);
    kt_task_prepare_block(&wait_list, &wq, false, 0U);
    __CPROVER_assert(cbmc_current_task.state == KT_TASK_STATE_BLOCKED,
                     "prepare_block marks task blocked");
    __CPROVER_assert(wait_list.count == 1,
                     "prepare_block inserts wait node");
    __CPROVER_assert(cbmc_cpu.sleepq.count == 0,
                     "untimed block does not enter sleepq");
    __CPROVER_assert(cbmc_current_task.wait.queue == &wq,
                     "prepare_block records wait queue");
    __CPROVER_assert(!cbmc_current_task.wait.timed,
                     "untimed block clears timed flag");

    kt_list_init(&wait_list);
    kt_list_node_init(&cbmc_current_task.links.wait);
    kt_list_node_init(&cbmc_current_task.links.sleep);
    cbmc_current_task.state = KT_TASK_STATE_RUNNING;
    cbmc_cpu.sleepq.count = 0;
    kt_list_init(&cbmc_cpu.sleepq);

    kt_task_prepare_block(&wait_list, &wq, true, deadline);
    __CPROVER_assert(cbmc_current_task.state == KT_TASK_STATE_BLOCKED,
                     "timed prepare_block marks task blocked");
    __CPROVER_assert(wait_list.count == 1,
                     "timed prepare_block inserts wait node");
    __CPROVER_assert(cbmc_cpu.sleepq.count == 1,
                     "timed block enters sleepq");
    __CPROVER_assert(cbmc_current_task.wait.timed,
                     "timed block records timed flag");
    __CPROVER_assert(cbmc_current_task.wait.deadline_ticks == deadline,
                     "timed block records deadline");

    return 0;
}
