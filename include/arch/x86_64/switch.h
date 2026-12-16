#ifndef TASK_LAB_ARCH_X86_64_SWITCH_H
#define TASK_LAB_ARCH_X86_64_SWITCH_H

#include "kt/types.h"

struct kt_task;

/*
 * 把当前 x86_64 的 callee-saved 上下文保存到 prev->sp，恢复
 * next->sp，然后返回到被恢复的任务或新任务。
 *
 * 切换函数自身不做任何断言；kernel/task.c 中的 kt_task_switch()
 * 负责检查并强制满足状态与中断约定。
 */
void arch_context_switch(struct kt_task *prev, struct kt_task *next);

/*
 * 为新任务构建初始栈帧。
 *
 * 位于 task->stack_high 的栈帧（从低到高）：
 *   r15, r14, r13, r12, rbx, rbp, 返回地址
 * 其中返回地址是 task_entry_trampoline，r12 保存 task 指针。
 * trampoline 把 r12 移到 rdi，验证 16 字节栈对齐，然后调用
 * kt_task_bootstrap()。
 */
void arch_task_init_context(struct kt_task *task);

/*
 * selftest 辅助函数：把 callee-saved GPR 设为由 pattern 推导出的值，
 * 调用 kt_task_switch(prev, next)，并返回切换出去期间发生变化的寄存器
 * 位掩码（0 表示全部保留）。
 *
 * 位 0：rbx，位 1：rbp，位 2：r12，位 3：r13，位 4：r14，位 5：r15。
 */
uint64_t arch_test_callee_saved(struct kt_task *prev, struct kt_task *next,
                                uint64_t pattern);

#endif /* TASK_LAB_ARCH_X86_64_SWITCH_H */
