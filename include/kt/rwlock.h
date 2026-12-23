#ifndef KT_RWLOCK_H
#define KT_RWLOCK_H

#include "kt/list.h"
#include "kt/spinlock.h"
#include "kt/types.h"

struct kt_task;

/*
 * 可睡眠读写锁。
 *
 * 多个 reader 可以同时持有读锁；writer 独占。存在等待 writer 时新的
 * reader 会阻塞（writer 优先）。最后一个 reader 释放时会唤醒等待 writer；
 * writer 释放时如果仍有等待 writer 则优先交给下一个 writer，否则唤醒等待
 * reader。
 *
 * 这是 sleeping lock，不是 spinlock：加锁/解锁只能在任务上下文使用，持有
 * 读锁时不能递归获取读锁，也不能升级为写锁；持有写锁时不能降级或递归获取
 * 写锁。它不支持 PI，也不提供超时版本。
 */
typedef struct kt_rwlock {
    kt_spinlock_t lock;             /* 保护下面全部状态 */
    kt_list_t reader_waiters;       /* task.links.wait 链表 */
    kt_list_t writer_waiters;       /* task.links.wait 链表 */
    uint32_t readers;               /* 当前 reader 数 */
    struct kt_task *writer;         /* 当前 writer 或 handoff 目标 */
    bool writer_handoff;            /* writer 是直接交接给它的 */
} kt_rwlock_t;

void kt_rwlock_init(kt_rwlock_t *rw);

/* 获取读锁；有 writer 或等待 writer 时睡眠。仅限任务上下文。 */
void kt_rwlock_read_lock(kt_rwlock_t *rw);

/* 释放当前任务持有的读锁。 */
void kt_rwlock_read_unlock(kt_rwlock_t *rw);

/* 获取写锁；有 reader、writer 或等待 writer 时睡眠。仅限任务上下文。 */
void kt_rwlock_write_lock(kt_rwlock_t *rw);

/* 释放当前任务持有的写锁。 */
void kt_rwlock_write_unlock(kt_rwlock_t *rw);

/* 尝试获取读锁，不阻塞。 */
bool kt_rwlock_read_trylock(kt_rwlock_t *rw);

/* 尝试获取写锁，不阻塞。 */
bool kt_rwlock_write_trylock(kt_rwlock_t *rw);

#endif /* KT_RWLOCK_H */
