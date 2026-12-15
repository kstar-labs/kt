#include "rt_mutex.h"

#include "atomic.h"
#include "cpu.h"
#include "panic.h"
#include "sched.h"
#include "spinlock.h"
#include "task.h"
#include "trap.h"
#include "types.h"

#define RT_MUTEX_PI_MAX_DEPTH 32U

static spinlock_t rt_mutex_pi_lock = SPINLOCK_INIT;

static struct task *rtm_waiter_from_node(list_node_t *node)
{
    return list_node_parent(node, struct task, links.wait);
}

static struct task *rtm_first_waiter(struct rt_mutex *mutex)
{
    list_node_t *node = list_first(&mutex->waiters);

    return node != NULL ? rtm_waiter_from_node(node) : NULL;
}

/*
 * 按有效 RT 优先级插入等待者，高优先级在前。同优先级保持 FIFO 顺序。
 * NORMAL 任务的有效优先级为 0，因此排在 RT 等待者之后。
 */
static void rtm_insert_waiter_locked(struct rt_mutex *mutex,
                                     struct task *task)
{
    list_node_t *node;

    if (list_contains(&mutex->waiters, &task->links.wait))
        panic("rt_mutex: task %u already waiting", task->id);
    task->pi.waiter_prio = task_effective_rt_prio(task);
    if (task->state != TASK_STATE_BLOCKED)
        panic("rt_mutex: task %u waits while state %u", task->id,
              (uint32_t)task->state);

    for (node = list_first(&mutex->waiters); node != NULL;
         node = list_node_next(node)) {
        struct task *other = rtm_waiter_from_node(node);

        if (task->pi.waiter_prio > other->pi.waiter_prio) {
            list_insert_before(&mutex->waiters, node, &task->links.wait);
            return;
        }
    }
    list_insert_last(&mutex->waiters, &task->links.wait);
}

static void rtm_remove_waiter_locked(struct rt_mutex *mutex,
                                     struct task *task)
{
    if (!list_contains(&mutex->waiters, &task->links.wait))
        panic("rt_mutex: task %u is not waiting", task->id);
    list_delete(&mutex->waiters, &task->links.wait);
}

/* 等待者继承的优先级发生变化后，对已入队的等待者重新排序。 */
static void rtm_reposition_waiter_locked(struct rt_mutex *mutex,
                                         struct task *task)
{
    rtm_remove_waiter_locked(mutex, task);
    rtm_insert_waiter_locked(mutex, task);
}

/* 单个 mutex 上最高的等待者优先级（无等待者时为 0）。 */
static uint8_t rtm_mutex_waiter_prio(struct rt_mutex *mutex)
{
    struct task *waiter = rtm_first_waiter(mutex);

    return waiter != NULL ? waiter->pi.waiter_prio : 0U;
}

/* @task 持有的所有 rt_mutex 中等待者的最高优先级。 */
static uint8_t rtm_owner_boost(struct task *task)
{
    uint8_t best = 0U;
    list_node_t *node;

    for (node = list_first(&task->pi.held_locks); node != NULL;
         node = list_node_next(node)) {
        struct rt_mutex *mutex =
            list_node_parent(node, struct rt_mutex, held_node);
        uint8_t prio = rtm_mutex_waiter_prio(mutex);

        if (prio > best)
            best = prio;
    }
    return best;
}

/*
 * 重新计算某个持有者的 pi.priority，并在其变化时更新该任务的有效调度类。
 * 当且仅当持有者的 pi.priority 发生变化时返回 true。
 */
static bool rtm_refresh_boost_locked(struct task *task)
{
    uint8_t boost = rtm_owner_boost(task);

    if (boost == task->pi.priority)
        return false;
    sched_set_pi_boost(task, boost);
    return true;
}

/*
 * 等待者的优先级发生变化后，先在它阻塞的 mutex 中重新排序，再沿 owner
 * 链逐级提升每个持有者，直到不再有优先级变化。这就是多级优先级继承路径。
 */
static void rtm_propagate_locked(struct rt_mutex *mutex)
{
    struct task *owner = mutex->owner;
    uint32_t depth = 0U;

    while (owner != NULL) {
        struct rt_mutex *blocked;

        if (depth++ >= RT_MUTEX_PI_MAX_DEPTH)
            panic("rt_mutex: PI chain deeper than %u", RT_MUTEX_PI_MAX_DEPTH);
        if (!rtm_refresh_boost_locked(owner))
            break;
        blocked = owner->pi.blocked_on;
        if (blocked == NULL)
            break;
        rtm_reposition_waiter_locked(blocked, owner);
        owner = blocked->owner;
    }
}

/*
 * 把 mutex 加入新持有者的已持锁链表。调用方已经设置 mutex->owner；
 * held_node 此时尚未加入任何链表。
 */
static void rtm_attach_owner_locked(struct rt_mutex *mutex, struct task *owner)
{
    if (list_contains(&owner->pi.held_locks, &mutex->held_node))
        panic("rt_mutex: owner %u already holds mutex", owner->id);
    list_insert_last(&owner->pi.held_locks, &mutex->held_node);
}

static void rtm_detach_owner_locked(struct rt_mutex *mutex, struct task *owner)
{
    if (!list_contains(&owner->pi.held_locks, &mutex->held_node))
        panic("rt_mutex: owner %u does not hold mutex", owner->id);
    list_delete(&owner->pi.held_locks, &mutex->held_node);
}

bool rt_mutex_task_is_waiting(struct task *task)
{
    uint64_t flags;
    bool waiting;

    if (task == NULL)
        return false;
    spin_lock_irqsave(&rt_mutex_pi_lock, &flags);
    waiting = task->pi.blocked_on != NULL;
    if ((atomic_load_acquire_u32(&task->pi.waiting) != 0U) != waiting)
        panic("rt_mutex_task_is_waiting: task %u wait mirror mismatch",
              task->id);
    spin_unlock_irqrestore(&rt_mutex_pi_lock, flags);
    return waiting;
}

void rt_mutex_init(rt_mutex_t *mutex)
{
    if (mutex == NULL)
        panic("rt_mutex_init: null mutex");
    mutex->owner = NULL;
    list_init(&mutex->waiters);
    list_node_init(&mutex->held_node);
}

void rt_mutex_lock(rt_mutex_t *mutex)
{
    struct task *cur;
    struct task *owner;
    uint64_t flags;
    bool waited = false;

    if (mutex == NULL)
        panic("rt_mutex_lock: null mutex");
    task_assert_can_block("rt_mutex_lock");
    cur = sched_current();

    for (;;) {
        spin_lock_irqsave(&rt_mutex_pi_lock, &flags);

        owner = mutex->owner;
        if (owner == cur) {
            /*
             * 所有权可以直接转移给一个正在睡眠的任务：解锁者会在唤醒它之前
             * 移除其 links.wait 并清除 pi.blocked_on。只有从未睡眠过的持有者
             * 再次加锁才算递归。
             */
            if (!waited)
                panic("rt_mutex_lock: recursive lock by task %u", cur->id);
            if (cur->pi.blocked_on != NULL)
                panic("rt_mutex_lock: woken owner %u still PI-blocked",
                      cur->id);
            if (cur->state != TASK_STATE_RUNNING)
                panic("rt_mutex_lock: woken owner %u is not RUNNING",
                      cur->id);
            spin_unlock_irqrestore(&rt_mutex_pi_lock, flags);
            return;
        }
        if (cur->state != TASK_STATE_RUNNING)
            panic("rt_mutex_lock: task %u is not RUNNING", cur->id);
        if (cur->pi.blocked_on != NULL)
            panic("rt_mutex_lock: task %u is already PI-blocked", cur->id);

        if (owner == NULL) {
            if (!list_is_empty(&mutex->waiters))
                panic("rt_mutex_lock: free mutex has waiters");
            mutex->owner = cur;
            rtm_attach_owner_locked(mutex, cur);
            spin_unlock_irqrestore(&rt_mutex_pi_lock, flags);
            return;
        }

        /*
         * 在 PI 锁下公布等待状态，然后阻塞。task_prepare_block 会在 rq_lock 下
         * 把节点插入队尾；随后在仍持有 PI 锁时立即按排序重新插入。在此期间
         * 任何 rt_mutex 解锁路径都无法观察到该链表，因为每个 rt_mutex 操作
         * 都必须获取这把锁。
         */
        cur->pi.blocked_on = mutex;
        cur->pi.waiter_prio = task_effective_rt_prio(cur);
        atomic_store_release_u32(&cur->pi.waiting, 1U);
        task_prepare_block(&mutex->waiters, NULL, false, 0U);
        list_delete(&mutex->waiters, &cur->links.wait);
        rtm_insert_waiter_locked(mutex, cur);

        rtm_propagate_locked(mutex);
        waited = true;
        spin_unlock_irqrestore(&rt_mutex_pi_lock, flags);
        task_block();
    }
}

bool rt_mutex_trylock(rt_mutex_t *mutex)
{
    struct task *cur;
    struct task *owner;
    uint64_t flags;
    bool acquired = false;

    if (mutex == NULL)
        panic("rt_mutex_trylock: null mutex");
    if (in_irq_context())
        panic("rt_mutex_trylock: called from IRQ context");
    cur = sched_current();
    if (cur == NULL)
        panic("rt_mutex_trylock: no current task");

    spin_lock_irqsave(&rt_mutex_pi_lock, &flags);
    owner = mutex->owner;
    if (owner == NULL) {
        if (!list_is_empty(&mutex->waiters))
            panic("rt_mutex_trylock: free mutex has waiters");
        mutex->owner = cur;
        rtm_attach_owner_locked(mutex, cur);
        acquired = true;
    }
    spin_unlock_irqrestore(&rt_mutex_pi_lock, flags);
    return acquired;
}

bool rt_mutex_unlock(rt_mutex_t *mutex)
{
    struct task *cur;
    struct task *next = NULL;
    list_node_t *node;
    uint64_t flags;
    bool ok = false;

    if (mutex == NULL)
        panic("rt_mutex_unlock: null mutex");
    if (in_irq_context())
        panic("rt_mutex_unlock: called from IRQ context");
    cur = sched_current();
    if (cur == NULL)
        panic("rt_mutex_unlock: no current task");

    spin_lock_irqsave(&rt_mutex_pi_lock, &flags);
    if (mutex->owner != cur)
        goto out;

    rtm_detach_owner_locked(mutex, cur);

    if (!list_is_empty(&mutex->waiters)) {
        node = list_delete_first(&mutex->waiters);
        next = rtm_waiter_from_node(node);
        if (next->pi.blocked_on != mutex)
            panic("rt_mutex_unlock: waiter %u blocked on wrong mutex",
                  next->id);
        mutex->owner = next;
        next->pi.blocked_on = NULL;
        next->pi.waiter_prio = 0U;
        atomic_store_release_u32(&next->pi.waiting, 0U);
        rtm_attach_owner_locked(mutex, next);
    } else {
        mutex->owner = NULL;
    }

    /* 先刷新旧持有者（它自身也可能在别处因 PI 被提升）。 */
    rtm_refresh_boost_locked(cur);
    if (next != NULL) {
        rtm_refresh_boost_locked(next);
        /*
         * 在仍持有 PI 锁（且 IF 已关闭）时唤醒。这样可以避免待处理的 self-IPI
         * 在调度器看到新持有者之前将当前任务调度走。
         */
        task_unblock(next);
    }
    ok = true;

out:
    spin_unlock_irqrestore(&rt_mutex_pi_lock, flags);
    return ok;
}
