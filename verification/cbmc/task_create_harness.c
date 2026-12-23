#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/task.h"
#include "kt/types.h"

static void cbmc_entry(void *arg)
{
    (void)arg;
}

/*
 * CBMC harness for kt_task_create_kthread() using the built-in default task
 * pool. It is compiled with KT_CONFIG_MAX_TASKS=1 and a 16-byte stack so the
 * default arrays and create loop stay small enough for CBMC.
 */
int main(void)
{
    struct kt_task_attr normal = {
        .cpu = 0U,
        .pinned = true,
        .policy = KT_TASK_SCHED_NORMAL,
        .rt_priority = 0U,
    };
    struct kt_task *task;
    struct kt_task *second;

    task = kt_task_create_kthread(cbmc_entry, NULL, &normal, "first");
    __CPROVER_assert(task != NULL, "create returns a task");
    if (task != NULL) {
        __CPROVER_assert(task->state == KT_TASK_STATE_READY,
                         "created task is READY before enqueue");
        __CPROVER_assert(task->id != 0U, "created task has an id");
        __CPROVER_assert(task->generation == 1U,
                         "created task generation starts at one");
        __CPROVER_assert(task->cpu.affinity == 0U,
                         "created task affinity matches request");
        __CPROVER_assert(task->cpu.pinned,
                         "created task pinned flag matches request");
        __CPROVER_assert(!task->cpu.on_cpu, "new task is not on_cpu");
        __CPROVER_assert(!task->sched.on_rq, "new task is not queued");
        __CPROVER_assert(task->sched.class == &kt_sched_class_fair,
                         "normal task uses fair class");
        __CPROVER_assert(task->ext != NULL, "new task has extension");
        __CPROVER_assert(task->stack_low != 0U &&
                         task->stack_high > task->stack_low,
                         "new task has a stack range");
        __CPROVER_assert(kt_task_check_canary(task),
                         "created task canary intact");
    }

    second = kt_task_create_kthread(cbmc_entry, NULL, &normal, "second");
    __CPROVER_assert(second == NULL, "full default pool returns NULL");

    return 0;
}
