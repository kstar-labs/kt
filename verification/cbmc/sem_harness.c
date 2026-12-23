#include "kt/sem.h"
#include "kt/types.h"

/*
 * CBMC harness for the non-blocking semaphore paths.
 *
 * A semaphore has no waiters here; down()/timeout paths are outside this
 * harness and are represented in the TLA+ model. Every operation is checked
 * against a simple count model, including the trydown-exactly-when-positive
 * rule and waiter-list cleanliness.
 */
int main(void)
{
    kt_sem_t sem;
    uint32_t initial;
    uint32_t expected;

    __CPROVER_assume(initial <= 2U);
    kt_sem_init(&sem, initial);
    expected = initial;

    __CPROVER_assert(sem.count == expected, "init count");
    __CPROVER_assert(sem.waiters.count == 0, "init waiters empty");

    for (uint32_t i = 0U; i < 4U; i++) {
        bool do_up;

        if (do_up) {
            kt_sem_up(&sem);
            expected++;
        } else {
            uint32_t before = sem.count;
            bool ok = kt_sem_trydown(&sem);

            if (ok) {
                __CPROVER_assert(before > 0U,
                                 "trydown success requires positive count");
                expected--;
            } else {
                __CPROVER_assert(before == 0U,
                                 "trydown failure requires zero count");
            }
        }

        __CPROVER_assert(sem.count == expected, "sem count matches model");
        __CPROVER_assert(sem.waiters.count == 0, "sem waiters remain empty");
        __CPROVER_assert(sem.lock.lock == 0U, "sem lock released");
        __CPROVER_assume(expected <= 8U);
    }

    return 0;
}
