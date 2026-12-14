#ifndef TASK_LAB_WAITQUEUE_H
#define TASK_LAB_WAITQUEUE_H

#include "list.h"
#include "spinlock.h"
#include "types.h"

struct task;

typedef bool (*wait_condition_fn)(void *arg);
typedef void (*wait_update_fn)(void *arg);

/*
 * Wait queue with one lock protecting the waiters plus the caller's
 * condition data.  The condition and update callbacks are invoked with
 * wq->lock held; they must not sleep, block, or acquire another lock, and
 * all accesses to the condition data must happen inside those callbacks.
 *
 * The lost-wakeup rule is: condition check + wait_node insertion +
 * state=BLOCKED happen while holding the same lock that the signaler uses
 * for its condition update.  Signalers should use wait_queue_signal_*()
 * (condition update + wake in one lock domain); wait_queue_update() and
 * wait_queue_wake_*() are available when those steps are deliberately split.
 */
typedef struct wait_queue {
    spinlock_t lock;
    list_t waiters;         /* list of task.wait_node */
} wait_queue_t;

void wait_queue_init(wait_queue_t *wq);

/*
 * Wait until cond(arg) is true or, when timeout_ticks != 0, until the
 * absolute deadline expires.  timeout_ticks == 0 waits without a timeout.
 * Returns true when the condition is true, false on timeout.  The callback
 * is called under wq->lock.  Must be called from a normal RUNNING task
 * context with preemption and local interrupts enabled.
 */
bool wait_queue_wait(wait_queue_t *wq, wait_condition_fn cond, void *arg,
                     uint32_t timeout_ticks);

/*
 * Mutate the wait condition under wq->lock without waking anyone.  The
 * signaler path is: update the condition, then call a wake function; both
 * use the same lock, so a waiter cannot miss the wakeup.  May be called
 * from task or IRQ context as long as the update callback is safe there.
 */
void wait_queue_update(wait_queue_t *wq, wait_update_fn update, void *arg);

/*
 * Combined signal operations: update the condition and wake under one
 * wq->lock critical section.  This is the recommended signaler path.
 * update may be NULL for a pure wake, but callers that change a condition
 * must do it inside the callback so the waiter cannot miss the change.
 * These never schedule; a woken task becomes READY (or wake_pending if
 * still on_cpu).
 */
void wait_queue_signal_one(wait_queue_t *wq, wait_update_fn update, void *arg);
void wait_queue_signal_all(wait_queue_t *wq, wait_update_fn update, void *arg);

/*
 * Remove waiters under wq->lock and make them runnable without touching the
 * condition.  The caller must already have made the condition true under
 * the same lock (normally via wait_queue_update()).
 */
void wait_queue_wake_one(wait_queue_t *wq);
void wait_queue_wake_all(wait_queue_t *wq);

/*
 * Timer-timeout helper: detach a BLOCKED task from its wait queue (if any)
 * and clear its timeout fields.  Does not make the task runnable; the tick
 * path follows with task_unblock().  Callable from IRQ context.
 */
void wait_queue_detach_waiter(struct task *task);

#endif /* TASK_LAB_WAITQUEUE_H */
