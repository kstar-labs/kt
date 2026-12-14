#ifndef TASK_LAB_MUTEX_H
#define TASK_LAB_MUTEX_H

#include "list.h"
#include "spinlock.h"
#include "types.h"

struct task;

/*
 * Simple non-recursive sleeping mutex (phase 6).
 *
 * The mutex lock protects owner + waiters; condition check, waiter insertion
 * and state=BLOCKED happen under that lock, so a concurrent unlock cannot
 * race between the check and the sleep.  It has no PI, no recursion and no
 * optimistic spinning: mutex_lock() either takes a free mutex or blocks.
 */
typedef struct mutex {
    spinlock_t lock;         /* protects owner + waiters */
    struct task *owner;
    list_t waiters;          /* list of task.links.wait, FIFO */
} mutex_t;

void mutex_init(mutex_t *mutex);

/* Acquire a mutex, sleeping until it is free.  Task context only. */
void mutex_lock(mutex_t *mutex);

/* Release a mutex owned by the current task and wake one waiter. */
void mutex_unlock(mutex_t *mutex);

#endif /* TASK_LAB_MUTEX_H */
