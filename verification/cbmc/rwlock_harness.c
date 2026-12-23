#include "kt/rwlock.h"
#include "kt/sched.h"
#include "kt/types.h"

/*
 * CBMC harness for the non-blocking rwlock paths.
 *
 * Waiters are not created here; blocking paths are covered by RWLock.tla.
 * The harness checks the public invariant of the no-waiter state:
 *   - read_trylock succeeds iff no writer;
 *   - write_trylock succeeds iff no writer and no readers;
 *   - reader count matches the model;
 *   - writer is either NULL or the current task;
 *   - the internal lock is released and waiter lists stay empty.
 */
int main(void)
{
    kt_rwlock_t rw;
    struct kt_task *current = kt_sched_current();
    uint32_t expected_readers = 0U;
    bool expected_writer = false;

    kt_rwlock_init(&rw);

    for (uint32_t i = 0U; i < 6U; i++) {
        uint32_t action;

        __CPROVER_assume(action < 4U);

        if (action == 0U) {
            bool expected = !expected_writer;
            bool ok = kt_rwlock_read_trylock(&rw);

            if (ok != expected)
                __CPROVER_assert(0, "read_trylock result mismatch");
            if (ok)
                expected_readers++;
        } else if (action == 1U) {
            __CPROVER_assume(expected_readers > 0U && !expected_writer);
            kt_rwlock_read_unlock(&rw);
            expected_readers--;
        } else if (action == 2U) {
            bool expected = !expected_writer && expected_readers == 0U;
            bool ok = kt_rwlock_write_trylock(&rw);

            if (ok != expected)
                __CPROVER_assert(0, "write_trylock result mismatch");
            if (ok) {
                expected_writer = true;
                __CPROVER_assert(rw.writer == current,
                                 "write_trylock installs current writer");
            }
        } else {
            __CPROVER_assume(expected_writer);
            kt_rwlock_write_unlock(&rw);
            expected_writer = false;
        }

        __CPROVER_assert(rw.readers == expected_readers,
                         "rwlock reader count matches model");
        __CPROVER_assert((rw.writer != NULL) == expected_writer,
                         "rwlock writer presence matches model");
        if (expected_writer)
            __CPROVER_assert(rw.writer == current,
                             "rwlock writer is current task");
        __CPROVER_assert(!rw.writer_handoff,
                         "rwlock no handoff in no-waiter model");
        __CPROVER_assert(rw.reader_waiters.count == 0,
                         "rwlock reader waiters remain empty");
        __CPROVER_assert(rw.writer_waiters.count == 0,
                         "rwlock writer waiters remain empty");
        __CPROVER_assert(rw.lock.lock == 0U, "rwlock internal lock released");
        __CPROVER_assert(!expected_writer || expected_readers == 0U,
                         "rwlock writer excludes readers");
    }

    return 0;
}
