#ifndef TASK_LAB_TRAP_H
#define TASK_LAB_TRAP_H

#include "kt/types.h"

/*
 * 硬件 trap frame。
 *
 * exception.S 生成的布局如下：
 *   r15..r8, rbp, rdi, rsi, rdx, rcx, rbx, rax,
 *   vector, error_code, rip, cs, rflags, rsp, ss
 *
 * vector/error_code 由桩代码压入（当 CPU 不压入 error_code 时使用哑值 0），
 * 因此每个向量都具有相同的帧布局。
 */
struct trap_frame {
    uint64_t r15;
    uint64_t r14;
    uint64_t r13;
    uint64_t r12;
    uint64_t r11;
    uint64_t r10;
    uint64_t r9;
    uint64_t r8;
    uint64_t rbp;
    uint64_t rdi;
    uint64_t rsi;
    uint64_t rdx;
    uint64_t rcx;
    uint64_t rbx;
    uint64_t rax;
    uint64_t vector;
    uint64_t error_code;
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
};

#define TRAP_VECTOR_BREAKPOINT 3U
#define TRAP_VECTOR_TIMER      0x20U
#define TRAP_VECTOR_IPI        0xF0U
#define TRAP_VECTOR_RESCHED    0xF1U
#define TRAP_VECTOR_SPURIOUS   0xFFU
#define TRAP_VECTOR_TEST_IRQ   0x81U /* test-only software interrupt */

void idt_init(void);
void idt_load(void);
void trap_dispatch(struct trap_frame *frame);

/*
 * 阶段 4 的 trap 返回调度钩子，并遵循阶段 5 的 preempt_count 规则。
 * exception.S 在 trap_dispatch() 之后、恢复 GPR/IRETQ 之前调用它。定时器 ISR
 * 本身从不调用调度器；该返回路径钩子只在当前任务可抢占时消费 need_resched。
 * 尚未消费的 need_resched 会留给 kt_preempt_enable()。
 */
void trap_return_check(void);

/* 当本 CPU 正在执行 trap_dispatch() 时返回 true。 */
bool in_irq_context(void);

/* 通过 IDT 执行 INT3。断点处理程序会返回，因此调用者可以验证 trap frame 是否
 * 被正确保存和恢复。 */
void trap_breakpoint_test(void);

/*
 * 测试专用的软件中断入口。回调在 trap_dispatch() 内运行，即
 * kt_port_in_irq_context() 为 true 的 IRQ 上下文；不得在此回调中阻塞。
 */
typedef void (*trap_test_irq_fn)(void *arg);
void trap_test_irq_install(trap_test_irq_fn fn, void *arg);
void trap_test_irq_trigger(void);

#endif /* TASK_LAB_TRAP_H */
