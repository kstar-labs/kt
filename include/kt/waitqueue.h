#ifndef KT_WAITQUEUE_H
#define KT_WAITQUEUE_H

#include "kt/list.h"
#include "kt/spinlock.h"
#include "kt/types.h"

struct kt_task;

typedef bool (*kt_wait_condition_fn)(void *arg);
typedef void (*kt_wait_update_fn)(void *arg);

/*
 * 等待队列：用一把锁同时保护等待者和调用者的条件数据。条件回调和更新回调在
 * 持有 wq->lock 的情况下调用；它们不得睡眠、阻塞或获取其他锁，并且所有对
 * 条件数据的访问都必须在这两个回调内完成。
 *
 * 丢失唤醒规则是：条件检查、links.wait 插入和 state=BLOCKED 必须在同一把锁
 * 下完成，而信号发送方也使用这把锁来更新条件（插入/状态更新步骤还会通过
 * kt_task_prepare_block() 获取本地 CPU 的 rq_lock）。信号发送方应使用
 * wait_queue_signal_*()（在同一个锁域内完成条件更新和唤醒）；只有在刻意拆分
 * 这些步骤时，才使用 kt_wait_queue_update() 和 wait_queue_wake_*()。
 */
typedef struct kt_wait_queue {
    kt_spinlock_t lock;
    kt_list_t waiters;         /* task.links.wait 链表 */
} kt_wait_queue_t;

void kt_wait_queue_init(kt_wait_queue_t *wq);

/*
 * 等待 cond(arg) 为真；当 timeout_ticks != 0 时，也等待绝对截止时间到期。
 * timeout_ticks == 0 表示无超时等待；非 0 值必须小于 2^31 tick（kt_timer_tick_reached()
 * 的半区间限制），更大值不在契约内。条件为真时返回 true，超时时返回 false。
 * 回调在 wq->lock 下调用。必须从普通的 RUNNING 任务上下文调用，且抢占和本地
 * 中断均已开启。
 */
bool kt_wait_queue_wait(kt_wait_queue_t *wq, kt_wait_condition_fn cond, void *arg,
                     uint32_t timeout_ticks);

/*
 * 在 wq->lock 下修改等待条件，但不唤醒任何任务。信号发送路径为：先更新条件，
 * 再调用唤醒函数；二者使用同一把锁，因此等待者不会错过唤醒。只要更新回调在该
 * 上下文中是安全的，任务上下文和 IRQ 上下文均可调用。
 */
void kt_wait_queue_update(kt_wait_queue_t *wq, kt_wait_update_fn update, void *arg);

/*
 * 组合式信号操作：在同一个 wq->lock 临界区内更新条件并唤醒。这是推荐的信号
 * 发送路径。update 可以为 NULL，表示仅唤醒；但会修改条件的调用者必须在该回调
 * 内完成修改，这样等待者才不会错过变化。这些函数永不调度；被唤醒的任务变为
 * READY（若仍处于 cpu.on_cpu，则记录 cpu.wake_pending）。
 */
void kt_wait_queue_signal_one(kt_wait_queue_t *wq, kt_wait_update_fn update, void *arg);
void kt_wait_queue_signal_all(kt_wait_queue_t *wq, kt_wait_update_fn update, void *arg);

/*
 * 在 wq->lock 下移除等待者并使其可运行，而不触碰条件。调用者必须已经在该锁下
 * 使条件为真（通常通过 kt_wait_queue_update()）。
 */
void kt_wait_queue_wake_one(kt_wait_queue_t *wq);
void kt_wait_queue_wake_all(kt_wait_queue_t *wq);

#endif /* KT_WAITQUEUE_H */
