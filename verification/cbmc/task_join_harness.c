#include "kt/kernel_cpu.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/types.h"

#define CBMC_TASKS 2U
#define CBMC_STACK_SIZE 128U

static struct kt_task cbmc_tasks[CBMC_TASKS];
static struct kt_kthread_ext cbmc_exts[CBMC_TASKS];
static uint8_t cbmc_stacks[CBMC_TASKS][CBMC_STACK_SIZE] KT_ALIGNED(16);
static uint64_t cbmc_canary_storage;
static uint32_t cbmc_release_count;

extern struct kt_cpu cbmc_cpu;
extern struct kt_task cbmc_current_task;
extern struct kt_task cbmc_idle_task;

static void cbmc_ext_release(struct kt_task_ext *ext)
{
    (void)ext;
    cbmc_release_count++;
}

static const struct kt_task_ext_ops cbmc_ext_ops = {
    .name = "cbmc-join",
    .release = cbmc_ext_release,
};

/*
 * CBMC harness for kt_task_join().
 *
 * The scheduler wait itself is stubbed (kt_wait_queue_wait returns true), so
 * target->exit.done is already true. The harness still runs the real handle
 * checks, context checks, canary check, extension release callback, slot
 * reclamation and generation preservation.
 */
int main(void)
{
    struct kt_task_storage storage;
    struct kt_task *target;
    struct kt_task_ext ext;
    int status = 0;

    storage.tasks = cbmc_tasks;
    storage.kthread_exts = cbmc_exts;
    storage.stacks = &cbmc_stacks[0][0];
    storage.task_count = CBMC_TASKS;
    storage.stack_size = CBMC_STACK_SIZE;
    __CPROVER_assert(kt_task_storage_configure(&storage),
                     "join harness storage configured");

    cbmc_current_task.id = 99U;
    cbmc_current_task.state = KT_TASK_STATE_RUNNING;
    cbmc_current_task.preempt_count = 0U;
    cbmc_idle_task.id = 98U;
    cbmc_cpu.current = &cbmc_current_task;
    cbmc_cpu.idle_task = &cbmc_idle_task;

    cbmc_canary_storage = 0x5A5A5A5A5A5A5A5AULL;
    target = &cbmc_tasks[0];
    target->state = KT_TASK_STATE_DEAD;
    target->exit.done = true;
    target->exit.status = 123;
    target->exit.claimed = false;
    target->cpu.on_cpu = false;
    target->cpu.switching_out = false;
    target->cpu.affinity = 0U;
    target->generation = 7U;
    target->stack_low = (uintptr_t)&cbmc_canary_storage;
    target->ext = &ext;
    ext.ops = &cbmc_ext_ops;
    cbmc_release_count = 0U;

    __CPROVER_assert(kt_task_check_canary(target),
                     "join target canary intact before join");
    __CPROVER_assert(kt_task_join(target, &status),
                     "join of completed dead task succeeds");
    __CPROVER_assert(status == 123, "join returns target exit status");
    __CPROVER_assert(cbmc_release_count == 1U,
                     "join invokes extension release once");
    __CPROVER_assert(target->state == KT_TASK_STATE_NEW,
                     "join releases target slot");
    __CPROVER_assert(target->id == 0U, "join clears target id");
    __CPROVER_assert(target->generation == 7U,
                     "join preserves generation for stale-handle detection");
    __CPROVER_assert(target->ext == NULL, "join clears target extension");
    __CPROVER_assert(!target->exit.claimed, "join clears claimed flag");
    __CPROVER_assert(!target->exit.done, "join clears done flag");
    __CPROVER_assert(kt_task_check_canary(target),
                     "slot release leaves canary storage intact");

    /* A slot already claimed by another joiner is rejected. */
    target->state = KT_TASK_STATE_DEAD;
    target->exit.done = true;
    target->exit.claimed = true;
    __CPROVER_assert(!kt_task_join(target, &status),
                     "already-claimed join is rejected");

    return 0;
}
