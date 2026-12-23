#include "kt/kernel_cpu.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/types.h"

extern struct kt_cpu cbmc_cpu;
extern struct kt_task cbmc_current_task;
extern struct kt_task cbmc_idle_task;
extern void (*cbmc_schedule_hook)(void);

static uint32_t cbmc_detach_count;
static uint32_t cbmc_exit_schedule_seen;
static uint64_t cbmc_canary_storage;

static void cbmc_detach(struct kt_task *task)
{
    (void)task;
    cbmc_detach_count++;
}

static const struct kt_task_ext_ops cbmc_exit_ops = {
    .name = "cbmc-exit",
    .detach = cbmc_detach,
};

static void cbmc_exit_schedule_hook(void)
{
    __CPROVER_assert(cbmc_current_task.state == KT_TASK_STATE_DEAD,
                     "exit marks current DEAD before scheduling");
    __CPROVER_assert(cbmc_current_task.exit.status == 77,
                     "exit stores status before scheduling");
    __CPROVER_assert(cbmc_detach_count == 1U,
                     "exit invokes extension detach once");
    cbmc_exit_schedule_seen = 1U;
}

/*
 * CBMC harness for the beginning of kt_task_exit().
 *
 * The scheduler call is stubbed to abort the path, because a real successful
 * exit never returns to the exiting task. The hook runs immediately at the
 * scheduling point and checks the state that exit must publish first.
 */
int main(void)
{
    struct kt_task_ext ext;

    cbmc_canary_storage = 0x5A5A5A5A5A5A5A5AULL;
    cbmc_current_task.id = 42U;
    cbmc_current_task.state = KT_TASK_STATE_RUNNING;
    cbmc_current_task.preempt_count = 0U;
    cbmc_current_task.cpu.affinity = 0U;
    cbmc_current_task.stack_low = (uintptr_t)&cbmc_canary_storage;
    kt_list_init(&cbmc_current_task.pi.held_locks);
    ext.ops = &cbmc_exit_ops;
    cbmc_current_task.ext = &ext;
    cbmc_idle_task.id = 0U;
    cbmc_cpu.current = &cbmc_current_task;
    cbmc_cpu.idle_task = &cbmc_idle_task;
    cbmc_cpu.rq_lock.lock = 0U;
    cbmc_detach_count = 0U;
    cbmc_exit_schedule_seen = 0U;
    cbmc_schedule_hook = cbmc_exit_schedule_hook;

    __CPROVER_assert(kt_task_check_canary(&cbmc_current_task),
                     "exit current canary intact");
    kt_task_exit(77);

    return 0;
}
