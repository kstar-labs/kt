#ifndef TASK_LAB_TASK_EXT_H
#define TASK_LAB_TASK_EXT_H

#include "types.h"

struct task;
struct task_ext;
struct process;
struct user_context;
struct vcpu;

/*
 * 任务执行域扩展。
 *
 * 调度策略（fair/RT/idle）与任务的执行域相互独立：同样一个 RT 任务可以是
 * kernel thread、user thread 或 vCPU。task->ext 描述执行域，task.sched 描述
 * 调度策略；共享资源（process/mm、VM/vcpu）由独立的引用计数对象持有。
 *
 * 当前只创建 kernel thread 域：uthread_ext/vcpu_ext 是后续阶段的占位结构，
 * 还没有对应的创建入口。执行域在入队前完成初始化，之后不可改变。
 *
 * 扩展生命周期：
 *   - detach：task_exit() 在任务变为 DEAD 之前调用一次，用于从 process/VM 的
 *     任务列表摘除；不能睡眠，也不能释放扩展本身。
 *   - release：task_join() 在任务换出签收后、槽位归还前调用一次，调用时
 *     不持有 task_pool_lock 且 IF 已恢复；用于最终释放 owner 引用和扩展存储。
 *   - 两个回调都可以为 NULL；普通 kernel thread 没有额外清理。
 *   - 用户态 trap/syscall 与 vCPU VM-exit 的分派钩子不在本阶段 ops 中；真正
 *     接入对应域时再扩展接口，不要把用户/guest 状态塞进 task_ext。
 */
enum task_domain {
    TASK_DOMAIN_KTHREAD = 0,
    TASK_DOMAIN_UTHREAD,
    TASK_DOMAIN_VCPU
};

struct task_ext_ops {
    const char *name;

    /* 退出路径：从 owner 列表摘除任务，不能阻塞或释放 ext。 */
    void (*detach)(struct task *task);

    /* 回收路径：完成 ext 的最终清理；不持有任务池锁。 */
    void (*release)(struct task_ext *ext);
};

struct task_ext {
    enum task_domain domain;
    const struct task_ext_ops *ops;
    uint32_t flags;
};

struct kthread_ext {
    struct task_ext base;
};

/* 后续用户线程阶段的骨架；process/user 由对应子系统实现。 */
struct uthread_ext {
    struct task_ext base;
    struct process *process;
    struct user_context *user;
};

/*
 * 后续 vCPU 阶段的骨架；语义上是 kernel-thread 的特化，guest 状态和 VM
 * 引用由 vcpu 子系统实现。
 */
struct vcpu_ext {
    struct task_ext base;
    struct vcpu *vcpu;
};

/* 把 ext 初始化为普通的、无回调的 kernel-thread 执行域。 */
void task_ext_init_kthread(struct kthread_ext *ext);

#endif /* TASK_LAB_TASK_EXT_H */
