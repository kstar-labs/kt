#include "kt/rwlock.h"
#include "kt/host.h"

#include "kt/sched.h"
#include "kt/task.h"
#include "kt/types.h"

static void rwlock_wake_readers_locked(kt_rwlock_t *rw)
{
    while (!kt_list_is_empty(&rw->reader_waiters)) {
        kt_list_node_t *node = kt_list_delete_first(&rw->reader_waiters);
        struct kt_task *reader =
            kt_list_node_parent(node, struct kt_task, links.wait);

        reader->wait.queue = NULL;
        (void)kt_task_unblock(reader);
    }
}

/*
 * 尝试把一个 writer 直接交接为 writer。等待者存在且可唤醒时返回 true；
 * 否则保持 writer == NULL 并返回 false。
 */
static bool rwlock_handoff_writer_locked(kt_rwlock_t *rw)
{
    while (!kt_list_is_empty(&rw->writer_waiters)) {
        kt_list_node_t *node = kt_list_delete_first(&rw->writer_waiters);
        struct kt_task *writer =
            kt_list_node_parent(node, struct kt_task, links.wait);

        writer->wait.queue = NULL;
        rw->writer = writer;
        rw->writer_handoff = true;
        if (kt_task_unblock(writer))
            return true;
        rw->writer = NULL;
        rw->writer_handoff = false;
    }
    return false;
}

static void rwlock_dispatch_locked(kt_rwlock_t *rw)
{
    if (!kt_list_is_empty(&rw->writer_waiters) &&
        rwlock_handoff_writer_locked(rw))
        return;
    rwlock_wake_readers_locked(rw);
}

void kt_rwlock_init(kt_rwlock_t *rw)
{
    if (rw == NULL)
        kt_host_panic("rwlock_init: null rwlock");

    kt_spinlock_init(&rw->lock);
    kt_list_init(&rw->reader_waiters);
    kt_list_init(&rw->writer_waiters);
    rw->readers = 0U;
    rw->writer = NULL;
    rw->writer_handoff = false;
}

void kt_rwlock_read_lock(kt_rwlock_t *rw)
{
    struct kt_task *cur;
    uint64_t flags;

    if (rw == NULL)
        kt_host_panic("rwlock_read_lock: null rwlock");

    kt_task_assert_can_block("rwlock_read_lock");
    cur = kt_sched_current();

    for (;;) {
        kt_spin_lock_irqsave(&rw->lock, &flags);

        if (kt_list_contains(&rw->reader_waiters, &cur->links.wait))
            kt_list_delete(&rw->reader_waiters, &cur->links.wait);
        cur->wait.queue = NULL;

        if (rw->writer == NULL && kt_list_is_empty(&rw->writer_waiters)) {
            rw->readers++;
            kt_spin_unlock_irqrestore(&rw->lock, flags);
            return;
        }

        if (cur->state != KT_TASK_STATE_RUNNING)
            kt_host_panic("rwlock_read_lock: task %u is not RUNNING", cur->id);

        kt_task_prepare_block(&rw->reader_waiters, NULL, false, 0U);
        kt_spin_unlock_irqrestore(&rw->lock, flags);

        kt_task_block();
    }
}

void kt_rwlock_read_unlock(kt_rwlock_t *rw)
{
    uint64_t flags;

    if (rw == NULL)
        kt_host_panic("rwlock_read_unlock: null rwlock");

    kt_spin_lock_irqsave(&rw->lock, &flags);
    if (rw->readers == 0U)
        kt_host_panic("rwlock_read_unlock: no readers");
    rw->readers--;
    if (rw->readers == 0U)
        rwlock_dispatch_locked(rw);
    kt_spin_unlock_irqrestore(&rw->lock, flags);
}

void kt_rwlock_write_lock(kt_rwlock_t *rw)
{
    struct kt_task *cur;
    uint64_t flags;

    if (rw == NULL)
        kt_host_panic("rwlock_write_lock: null rwlock");

    kt_task_assert_can_block("rwlock_write_lock");
    cur = kt_sched_current();

    for (;;) {
        kt_spin_lock_irqsave(&rw->lock, &flags);

        if (rw->writer == cur) {
            if (rw->writer_handoff) {
                rw->writer_handoff = false;
                kt_spin_unlock_irqrestore(&rw->lock, flags);
                return;
            }
            kt_host_panic("rwlock_write_lock: recursive write lock");
        }

        if (kt_list_contains(&rw->writer_waiters, &cur->links.wait))
            kt_list_delete(&rw->writer_waiters, &cur->links.wait);
        cur->wait.queue = NULL;

        if (rw->writer == NULL && rw->readers == 0U &&
            kt_list_is_empty(&rw->writer_waiters)) {
            rw->writer = cur;
            kt_spin_unlock_irqrestore(&rw->lock, flags);
            return;
        }

        if (cur->state != KT_TASK_STATE_RUNNING)
            kt_host_panic("rwlock_write_lock: task %u is not RUNNING", cur->id);

        kt_task_prepare_block(&rw->writer_waiters, NULL, false, 0U);
        kt_spin_unlock_irqrestore(&rw->lock, flags);

        kt_task_block();
    }
}

void kt_rwlock_write_unlock(kt_rwlock_t *rw)
{
    struct kt_task *cur;
    uint64_t flags;

    if (rw == NULL)
        kt_host_panic("rwlock_write_unlock: null rwlock");

    cur = kt_sched_current();
    if (cur == NULL)
        kt_host_panic("rwlock_write_unlock: no current task");

    kt_spin_lock_irqsave(&rw->lock, &flags);
    if (rw->writer != cur)
        kt_host_panic("rwlock_write_unlock: task %u is not writer", cur->id);
    rw->writer = NULL;
    rw->writer_handoff = false;
    rwlock_dispatch_locked(rw);
    kt_spin_unlock_irqrestore(&rw->lock, flags);
}

bool kt_rwlock_read_trylock(kt_rwlock_t *rw)
{
    uint64_t flags;
    bool ok = false;

    if (rw == NULL)
        kt_host_panic("rwlock_read_trylock: null rwlock");

    kt_spin_lock_irqsave(&rw->lock, &flags);
    if (rw->writer == NULL && kt_list_is_empty(&rw->writer_waiters)) {
        rw->readers++;
        ok = true;
    }
    kt_spin_unlock_irqrestore(&rw->lock, flags);
    return ok;
}

bool kt_rwlock_write_trylock(kt_rwlock_t *rw)
{
    uint64_t flags;
    bool ok = false;

    if (rw == NULL)
        kt_host_panic("rwlock_write_trylock: null rwlock");

    kt_spin_lock_irqsave(&rw->lock, &flags);
    if (rw->writer == NULL && rw->readers == 0U &&
        kt_list_is_empty(&rw->writer_waiters)) {
        rw->writer = kt_sched_current();
        rw->writer_handoff = false;
        ok = true;
    }
    kt_spin_unlock_irqrestore(&rw->lock, flags);
    return ok;
}
