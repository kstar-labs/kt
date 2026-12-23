#ifndef KT_SEM_H
#define KT_SEM_H

#include "kt/list.h"
#include "kt/spinlock.h"
#include "kt/types.h"

/*
 * 计数信号量。
 *
 * count 是权威状态：up() 递增计数并唤醒一个有效等待者；down() 在计数大于
 * 0 时减一并返回，否则阻塞。等待者被唤醒后必须重新检查计数，不假设自己必然
 * 获得了一个计数。等待顺序不保证 FIFO；需要所有权公平的场景应使用 mutex。
 */
typedef struct kt_sem {
    kt_spinlock_t lock;
    kt_list_t waiters;          /* task.links.wait 链表 */
    uint32_t count;
} kt_sem_t;

void kt_sem_init(kt_sem_t *sem, uint32_t initial_count);

/* 获取一个计数；没有可用计数时睡眠。仅限任务上下文。 */
void kt_sem_down(kt_sem_t *sem);

/* 尝试获取一个计数，不阻塞。任务/IRQ 上下文均可调用。 */
bool kt_sem_trydown(kt_sem_t *sem);

/*
 * 获取一个计数；timeout_ticks == 0 表示无限等待，非 0 为相对 tick 超时。
 * 超时返回 false，获取成功返回 true。仅限任务上下文。
 */
bool kt_sem_down_timeout(kt_sem_t *sem, uint32_t timeout_ticks);

/* 释放一个计数并唤醒一个有效等待者；可在任务或 IRQ 上下文调用。 */
void kt_sem_up(kt_sem_t *sem);

#endif /* KT_SEM_H */
