#ifndef KT_KERNEL_PORT_H
#define KT_KERNEL_PORT_H

#include "kt/types.h"

struct kt_cpu;
struct kt_task;

/*
 * 任务/调度运行时的架构端口。
 *
 * 核心源码只调用这里的 kt_port_* 接口，不包含架构头文件，也不直接访问
 * 中断控制、LAPIC、trap frame 或上下文切换汇编。移植一个内核时实现这些
 * 函数即可；x86_64 参考实现在 port/x86_64/kernel_port.c。
 *
 * 所有函数都在模块需要的最小语义上定义，不要求宿主采用某一种 CPU 架构。
 */
uint64_t kt_port_irq_save(void);
void kt_port_irq_restore(uint64_t flags);
void kt_port_irq_enable(void);
bool kt_port_irq_enabled(void);
bool kt_port_irq_flags_enabled(uint64_t flags);

/* 自旋等待提示；可以只是编译器屏障/空操作。 */
void kt_port_cpu_relax(void);

/*
 * 返回当前 CPU 的 struct kt_cpu 对象。宿主必须在任何调度器使用前完成每 CPU
 * 存储的绑定；模块的 current/idle/queue 状态都以该对象为根。
 */
struct kt_cpu *kt_port_this_cpu(void);

/* 当本 CPU 正在异常/中断分发上下文时返回 true；不得加锁。 */
bool kt_port_in_irq_context(void);

/*
 * 保存 prev 的上下文到 prev 的实现相关位置，并恢复 next 的上下文。
 * 调用时本地中断必须已关闭。next 的初始上下文由 kt_port_task_init_context()
 * 准备；新任务第一次运行时必须进入模块的 kt_task_bootstrap(next)。
 */
void kt_port_context_switch(struct kt_task *prev, struct kt_task *next);

/*
 * 为新任务建立初始上下文。kt_port_context_switch() 第一次切换到该任务后，
 * 必须进入 kt_task_bootstrap(task)，由模块完成中断使能、入口调用和退出处理。
 */
void kt_port_task_init_context(struct kt_task *task);

/*
 * 向逻辑 CPU cpu_index 发送 reschedule IPI。调度器在持有本 CPU 的
 * rq_lock/关中断路径中调用；目标 CPU 的 IPI 处理必须最终让模块观察到
 * need_resched。
 */
void kt_port_send_resched_ipi(uint32_t cpu_index);

/* BSP 启动任务使用的栈区间（低地址/高地址），仅在 kt_task_init_boot() 中使用。 */
void kt_port_boot_stack_bounds(uintptr_t *stack_low, uintptr_t *stack_high);

#endif /* KT_KERNEL_PORT_H */
