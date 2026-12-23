#ifndef KT_COMPLETION_H
#define KT_COMPLETION_H

#include "kt/list.h"
#include "kt/spinlock.h"
#include "kt/types.h"

/*
 * 一次性完成事件（completion）。
 *
 * state 由内部 spinlock 保护。complete() 递增完成计数并唤醒一个等待者；
 * complete_all() 设置持久完成状态并唤醒全部等待者。wait()/wait_timeout()
 * 消费一个完成计数；complete_all() 之后，新的 wait() 立即返回。
 */
typedef struct kt_completion {
    kt_spinlock_t lock;
    kt_list_t waiters;          /* task.links.wait 链表 */
    uint32_t done;              /* 尚未消费的 complete() 计数 */
    bool all_done;              /* complete_all() 后持久为真，直到 init */
} kt_completion_t;

void kt_completion_init(kt_completion_t *completion);

/* 等待并消费一次完成；没有完成时阻塞。仅限任务上下文。 */
void kt_completion_wait(kt_completion_t *completion);

/*
 * 等待并消费一次完成；timeout_ticks == 0 表示无限等待，非 0 为相对 tick
 * 超时。超时返回 false，完成返回 true。仅限任务上下文。
 */
bool kt_completion_wait_timeout(kt_completion_t *completion,
                                uint32_t timeout_ticks);

/* 尝试消费一次完成，不阻塞。任务/IRQ 上下文均可调用。 */
bool kt_completion_try_wait(kt_completion_t *completion);

/* 完成一次；可在任务或 IRQ 上下文调用。 */
void kt_completion_complete(kt_completion_t *completion);

/* 完成全部等待者并保持完成状态直到重新 init；可跨上下文调用。 */
void kt_completion_complete_all(kt_completion_t *completion);

/* 查询是否存在完成事件，不消费。 */
bool kt_completion_done(kt_completion_t *completion);

#endif /* KT_COMPLETION_H */
