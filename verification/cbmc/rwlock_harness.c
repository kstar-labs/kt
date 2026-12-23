#include "kt/rwlock.h"
#include "kt/sched.h"
#include "kt/task.h"
#include "kt/types.h"

extern uint32_t cbmc_unblock_count;
extern struct kt_task cbmc_current_task;
extern struct kt_task *cbmc_current;
extern void (*cbmc_block_hook)(void);

static kt_rwlock_t *block_test_rw;
static struct kt_task *block_test_writer;
static struct kt_task *block_test_reader;

static void wake_reader_from_writer(void)
{
    struct kt_task *saved = cbmc_current;

    cbmc_current = block_test_writer;
    kt_rwlock_write_unlock(block_test_rw);
    cbmc_current = saved;
}

static void wake_writer_from_reader(void)
{
    kt_rwlock_read_unlock(block_test_rw);
}

/*
 * CBMC harness for the rwlock paths.
 *
 * The first section checks the public invariant of the no-waiter state.
 * The later sections exercise waiters, direct handoff, and the blocking
 * acquisition loops with a harness hook that simulates the peer wakeup:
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

    /* Waiters and direct writer handoff: actual dispatch code in rwlock.c. */
    {
        static struct kt_task writer1;
        static struct kt_task writer2;
        static struct kt_task reader1;
        static struct kt_task reader2;
        static struct kt_task writer3;

        kt_list_node_init(&writer1.links.wait);
        kt_list_node_init(&writer2.links.wait);
        kt_list_node_init(&reader1.links.wait);
        kt_list_node_init(&reader2.links.wait);
        kt_list_node_init(&writer3.links.wait);

        kt_rwlock_init(&rw);
        rw.writer = current;
        kt_list_insert_last(&rw.writer_waiters, &writer1.links.wait);
        kt_list_insert_last(&rw.writer_waiters, &writer2.links.wait);
        cbmc_unblock_count = 0U;
        kt_rwlock_write_unlock(&rw);
        __CPROVER_assert(rw.writer == &writer1,
                         "write_unlock hands off to first writer");
        __CPROVER_assert(rw.writer_handoff,
                         "write_unlock marks direct handoff");
        __CPROVER_assert(rw.writer_waiters.count == 1,
                         "write_unlock leaves second writer queued");
        __CPROVER_assert(cbmc_unblock_count == 1U,
                         "write_unlock wakes exactly one writer");
        __CPROVER_assert(writer1.wait.queue == NULL,
                         "handoff clears writer wait queue");

        /* No writer waiters: last reader release wakes all waiting readers. */
        kt_rwlock_init(&rw);
        rw.readers = 1U;
        kt_list_insert_last(&rw.reader_waiters, &reader1.links.wait);
        kt_list_insert_last(&rw.reader_waiters, &reader2.links.wait);
        cbmc_unblock_count = 0U;
        kt_rwlock_read_unlock(&rw);
        __CPROVER_assert(rw.readers == 0U, "read_unlock clears reader count");
        __CPROVER_assert(rw.reader_waiters.count == 0,
                         "read_unlock wakes all readers");
        __CPROVER_assert(cbmc_unblock_count == 2U,
                         "read_unlock wakes both readers");
        __CPROVER_assert(rw.writer == NULL,
                         "read_unlock leaves writer slot empty");

        /* Writer priority: last reader hands off to a waiting writer and keeps
           waiting readers blocked. */
        kt_rwlock_init(&rw);
        rw.readers = 1U;
        kt_list_insert_last(&rw.reader_waiters, &reader1.links.wait);
        kt_list_insert_last(&rw.writer_waiters, &writer3.links.wait);
        cbmc_unblock_count = 0U;
        kt_rwlock_read_unlock(&rw);
        __CPROVER_assert(rw.readers == 0U,
                         "writer-priority read_unlock clears readers");
        __CPROVER_assert(rw.writer == &writer3,
                         "read_unlock hands off to waiting writer");
        __CPROVER_assert(rw.writer_handoff,
                         "read_unlock writer handoff marked");
        __CPROVER_assert(rw.reader_waiters.count == 1,
                         "writer-priority read_unlock keeps reader waiting");
        __CPROVER_assert(cbmc_unblock_count == 1U,
                         "writer-priority read_unlock wakes one writer");
    }

    /* Blocking read acquisition: writer holds, reader sleeps, writer releases
       and wakes this reader; read_lock() then returns with the reader count. */
    {
        static struct kt_task blocking_reader;
        static struct kt_task blocking_writer;

        kt_list_node_init(&blocking_reader.links.wait);
        blocking_reader.state = KT_TASK_STATE_RUNNING;
        blocking_writer.state = KT_TASK_STATE_RUNNING;

        kt_rwlock_init(&rw);
        rw.writer = &blocking_writer;
        cbmc_current = &blocking_reader;
        block_test_rw = &rw;
        block_test_writer = &blocking_writer;
        block_test_reader = &blocking_reader;
        cbmc_block_hook = wake_reader_from_writer;
        cbmc_unblock_count = 0U;

        kt_rwlock_read_lock(&rw);
        __CPROVER_assert(rw.readers == 1U,
                         "blocked reader acquires after wakeup");
        __CPROVER_assert(rw.writer == NULL,
                         "reader acquisition leaves writer empty");
        __CPROVER_assert(rw.reader_waiters.count == 0,
                         "woken reader is removed from reader waiters");
        __CPROVER_assert(cbmc_unblock_count == 1U,
                         "writer release wakes blocked reader");
        cbmc_current = &cbmc_current_task;
    }

    /* Blocking write acquisition: reader holds, writer sleeps, last reader
       releases and directly hands the lock to the waiting writer. */
    {
        static struct kt_task blocking_writer2;

        kt_list_node_init(&blocking_writer2.links.wait);
        blocking_writer2.state = KT_TASK_STATE_RUNNING;

        kt_rwlock_init(&rw);
        rw.readers = 1U;
        cbmc_current = &blocking_writer2;
        block_test_rw = &rw;
        cbmc_block_hook = wake_writer_from_reader;
        cbmc_unblock_count = 0U;

        kt_rwlock_write_lock(&rw);
        __CPROVER_assert(rw.writer == &blocking_writer2,
                         "blocked writer receives direct handoff");
        __CPROVER_assert(!rw.writer_handoff,
                         "write_lock consumes the handoff flag");
        __CPROVER_assert(rw.readers == 0U,
                         "write acquisition has no readers");
        __CPROVER_assert(rw.writer_waiters.count == 0,
                         "woken writer is removed from writer waiters");
        __CPROVER_assert(cbmc_unblock_count == 1U,
                         "last reader release wakes blocked writer");
        cbmc_current = &cbmc_current_task;
    }

    return 0;
}
