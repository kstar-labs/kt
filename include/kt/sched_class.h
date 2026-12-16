#ifndef KT_SCHED_CLASS_H
#define KT_SCHED_CLASS_H

#include "kt/types.h"

struct kt_cpu;
struct kt_task;

/*
 * 调度类（阶段 7a）。
 *
 * 调度类负责其所属任务的运行队列组织和调度策略。这些钩子在持有目标 CPU 的
 * rq_lock 时调用；enqueue/dequeue/pick_next 在调用者边界上以关中断状态运行，
 * tick 则从定时器 IRQ 上下文运行。钩子不得睡眠、阻塞、调度或获取其他锁。调度器
 * 按 sched.c 中声明的优先级顺序选择调度类；没有可运行任务的类由 pick_next()
 * 返回 NULL。
 *
 * 当本次 tick 应导致重新调度时，tick() 返回 true（例如 fair 记账，或 RR 时间片
 * 耗尽）。FIFO RT 和 idle 类的 tick 可以返回 false，从而让定时器 ISR 不强制
 * 切换。
 */
struct kt_sched_class {
    const char *name;
    void (*enqueue)(struct kt_cpu *cpu, struct kt_task *task);
    void (*dequeue)(struct kt_cpu *cpu, struct kt_task *task);
    struct kt_task *(*pick_next)(struct kt_cpu *cpu);
    bool (*tick)(struct kt_cpu *cpu, struct kt_task *task);
};

/*
 * 先尝试更高优先级的调度类；idle 是最终回退。阶段 8 将 RT 插在 fair 之前；
 * fair 是 NORMAL 策略。
 */
extern const struct kt_sched_class kt_sched_class_rt;
extern const struct kt_sched_class kt_sched_class_fair;
extern const struct kt_sched_class kt_sched_class_idle;

/*
 * fair 相对权重。刻意尚未提供 nice 值映射：1024 是默认值，也是 vruntime 记账
 * 基准。权重为 2048 的任务获得的 CPU 份额是权重 1024 任务的两倍。
 */
#define KT_SCHED_WEIGHT_DEFAULT 1024U
#define KT_SCHED_WEIGHT_MIN     1U
#define KT_SCHED_WEIGHT_MAX     1048576U

#endif /* KT_SCHED_CLASS_H */
