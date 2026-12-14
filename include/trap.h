#ifndef TASK_LAB_TRAP_H
#define TASK_LAB_TRAP_H

#include "types.h"

/*
 * Hardware trap frame.
 *
 * Layout produced by exception.S:
 *   r15..r8, rbp, rdi, rsi, rdx, rcx, rbx, rax,
 *   vector, error_code, rip, cs, rflags, rsp, ss
 *
 * vector/error_code are pushed by the stub (dummy error_code 0 when the
 * CPU does not push one) so every vector has the same frame layout.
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

void idt_init(void);
void idt_load(void);
void trap_dispatch(struct trap_frame *frame);

/*
 * Phase 4 trap-return scheduling hook, respecting phase 5 preempt_count.
 * exception.S calls this after trap_dispatch() and before restoring
 * GPRs/IRETQ.  The timer ISR itself never calls the scheduler; this
 * return-path hook consumes need_resched only when the current task is
 * preemptible.  A pending need_resched is left for preempt_enable().
 */
void trap_return_check(void);

/* True while trap_dispatch() is executing on this CPU. */
bool in_irq_context(void);

/* Execute INT3 through the IDT.  The breakpoint handler returns, so callers
 * can verify that the trap frame was saved and restored correctly. */
void trap_breakpoint_test(void);

#endif /* TASK_LAB_TRAP_H */
