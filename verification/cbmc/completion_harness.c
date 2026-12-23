#include "kt/completion.h"
#include "kt/types.h"

/*
 * CBMC harness for the non-blocking completion paths.
 *
 * Waiters are produced by the blocking path and covered by the TLA+ model.
 * Here all operations are checked against a simple model of done/allDone:
 *   - complete increments done only while allDone is false;
 *   - complete_all is persistent;
 *   - try_wait returns true iff allDone or done > 0;
 *   - try_wait consumes one done count unless allDone is true.
 */
int main(void)
{
    kt_completion_t completion;
    uint32_t expected_done = 0U;
    bool expected_all_done = false;

    kt_completion_init(&completion);

    for (uint32_t i = 0U; i < 6U; i++) {
        uint32_t action;

        __CPROVER_assume(action < 3U);

        if (action == 0U) {
            if (!expected_all_done)
                expected_done++;
            kt_completion_complete(&completion);
        } else if (action == 1U) {
            expected_all_done = true;
            kt_completion_complete_all(&completion);
        } else {
            bool before_all_done = expected_all_done;
            bool expected_result = expected_all_done ||
                                   (expected_done > 0U);
            bool result = kt_completion_try_wait(&completion);

            if (result != expected_result)
                __CPROVER_assert(0, "try_wait result mismatch");
            if (!before_all_done && result)
                expected_done--;
        }

        __CPROVER_assert(completion.done == expected_done,
                         "completion done matches model");
        __CPROVER_assert(completion.all_done == expected_all_done,
                         "completion all_done matches model");
        __CPROVER_assert(completion.waiters.count == 0,
                         "completion waiters remain empty");
        __CPROVER_assert(completion.lock.lock == 0U,
                         "completion lock released");
    }

    return 0;
}
