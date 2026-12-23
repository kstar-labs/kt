#include "kt/sched.h"
#include "kt/task.h"
#include "kt/types.h"

#define CBMC_TASKS 2U
#define CBMC_STACK_SIZE 128U

static struct kt_task cbmc_tasks[CBMC_TASKS];
static struct kt_kthread_ext cbmc_exts[CBMC_TASKS];
static uint8_t cbmc_stacks[CBMC_TASKS][CBMC_STACK_SIZE] KT_ALIGNED(16);
static uint64_t cbmc_canary_storage;

/*
 * CBMC harness for the task identity/handle layer.
 *
 * This checks pool storage configuration, generation-based stale-handle
 * rejection and stack-canary validation. Task creation, scheduling,
 * blocking and join wait/exit paths are intentionally outside this harness;
 * they depend on the scheduler/waitqueue and are covered by other harnesses
 * and the TLA+ models.
 */
int main(void)
{
    struct kt_task_storage storage;
    struct kt_task_handle handle = { 0U, 0U };
    struct kt_task_handle first = { 0U, 0U };
    struct kt_task_handle second = { 0U, 0U };
    struct kt_task_storage invalid;

    storage.tasks = cbmc_tasks;
    storage.kthread_exts = cbmc_exts;
    storage.stacks = &cbmc_stacks[0][0];
    storage.task_count = CBMC_TASKS;
    storage.stack_size = CBMC_STACK_SIZE;

    invalid = storage;
    invalid.tasks = NULL;
    __CPROVER_assert(!kt_task_storage_configure(&invalid),
                     "null task storage rejected");
    invalid = storage;
    invalid.stacks = &cbmc_stacks[0][1];
    __CPROVER_assert(!kt_task_storage_configure(&invalid),
                     "unaligned stack storage rejected");
    invalid = storage;
    invalid.task_count = 0U;
    __CPROVER_assert(!kt_task_storage_configure(&invalid),
                     "empty task storage rejected");

    __CPROVER_assert(kt_task_storage_configure(&storage),
                     "valid task storage configured");
    __CPROVER_assert(kt_task_storage_configure(&storage),
                     "storage can still be reconfigured before first use");

    __CPROVER_assert(!kt_task_handle_from_task(&cbmc_tasks[0], &handle),
                     "NEW slot has no valid handle");
    __CPROVER_assert(!kt_task_handle_is_valid(handle),
                     "invalid handle rejected");

    cbmc_tasks[0].state = KT_TASK_STATE_READY;
    cbmc_tasks[0].generation = 1U;
    __CPROVER_assert(kt_task_handle_from_task(&cbmc_tasks[0], &first),
                     "READY slot has a handle");
    __CPROVER_assert(first.slot == 0U && first.generation == 1U,
                     "handle identifies slot and generation");
    __CPROVER_assert(kt_task_handle_is_valid(first),
                     "current generation handle accepted");
    __CPROVER_assert(!kt_task_handle_from_current(&handle),
                     "current stub task is outside the pool");

    cbmc_tasks[0].state = KT_TASK_STATE_NEW;
    __CPROVER_assert(!kt_task_handle_is_valid(first),
                     "stale handle rejected after slot release");
    cbmc_tasks[0].state = KT_TASK_STATE_READY;
    cbmc_tasks[0].generation = 2U;
    __CPROVER_assert(!kt_task_handle_is_valid(first),
                     "stale generation rejected after slot reuse");
    __CPROVER_assert(kt_task_handle_from_task(&cbmc_tasks[0], &second),
                     "reused slot has a new handle");
    __CPROVER_assert(second.slot == 0U && second.generation == 2U,
                     "reused handle carries new generation");
    __CPROVER_assert(kt_task_handle_is_valid(second),
                     "new generation handle accepted");

    __CPROVER_assert(!kt_task_handle_from_task(NULL, &handle),
                     "null task has no handle");
    __CPROVER_assert(!kt_task_handle_from_task(&cbmc_tasks[0], NULL),
                     "null output rejected");
    __CPROVER_assert(!kt_task_handle_from_task((struct kt_task *)&cbmc_canary_storage, &handle),
                     "non-pool task rejected");
    handle.generation = 1U;
    handle.slot = CBMC_TASKS;
    __CPROVER_assert(!kt_task_handle_is_valid(handle),
                     "out-of-range slot rejected");

    cbmc_canary_storage = 0x5A5A5A5A5A5A5A5AULL;
    cbmc_tasks[1].stack_low = (uintptr_t)&cbmc_canary_storage;
    __CPROVER_assert(kt_task_check_canary(&cbmc_tasks[1]),
                     "intact stack canary accepted");
    cbmc_canary_storage = 0U;
    __CPROVER_assert(!kt_task_check_canary(&cbmc_tasks[1]),
                     "corrupted stack canary rejected");

    return 0;
}
