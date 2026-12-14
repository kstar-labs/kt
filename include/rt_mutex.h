#ifndef TASK_LAB_RT_MUTEX_H
#define TASK_LAB_RT_MUTEX_H

#include "list.h"
#include "types.h"

struct task;

/*
 * Priority-inheriting sleeping mutex (phase 8).
 *
 * All PI state is protected by one global spinlock in rt_mutex.c.  Lock order
 * is rt_mutex global PI lock -> rq_lock; the scheduler never takes the PI
 * lock.  A task owns a mutex through m->held_node (in task.held_rt_mutexes)
 * and waits on at most one mutex through task.wait_node.
 *
 * Ownership is transferred directly to the highest-priority waiter.  The
 * owner's temporary pi_priority is the maximum priority of the waiters on
 * all rt_mutexes it holds; propagation follows owner->pi_blocked_on chains.
 * Base priority, class and FIFO/RR policy are never overwritten.
 */
typedef struct rt_mutex {
    struct task *owner;
    list_t waiters;          /* sorted by task.pi_waiter_prio, high first */
    list_node_t held_node;   /* link in owner->held_rt_mutexes */
} rt_mutex_t;

void rt_mutex_init(rt_mutex_t *mutex);

/* Acquire, sleeping with priority inheritance until ownership is granted. */
void rt_mutex_lock(rt_mutex_t *mutex);

/* Non-blocking acquire; true iff the mutex was free. */
bool rt_mutex_trylock(rt_mutex_t *mutex);

/* Release and transfer ownership.  Returns false if caller is not the owner. */
bool rt_mutex_unlock(rt_mutex_t *mutex);

/*
 * True while @task is blocked in rt_mutex_lock.  Affinity migration is
 * rejected for such tasks in phase 8: the PI graph, wait list and direct
 * ownership transfer assume the blocked task does not move CPUs.
 */
bool rt_mutex_task_is_waiting(struct task *task);

#endif /* TASK_LAB_RT_MUTEX_H */
