/*
 * Deterministic callee-saved-register test for the context switch.
 *
 * uint64_t arch_test_callee_saved(struct task *prev, struct task *next,
 *                                  uint64_t pattern);
 *
 * Loads distinct pattern-derived values into rbx, rbp, r12-r15, calls
 * task_switch(prev, next), and, after the switch returns, reports which of
 * those registers changed.  The helper itself follows the SysV ABI: it saves
 * and restores the caller's callee-saved registers around the patterns.
 */

.section .text
.code64
.extern task_switch

.globl arch_test_callee_saved
.type arch_test_callee_saved, @function
arch_test_callee_saved:
    /* Save the caller's callee-saved registers. */
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    /*
     * Save prev/next/pattern.  After these pushes the stack is 16-byte
     * aligned for the call below:
     *   [rsp+0]  pattern
     *   [rsp+8]  next
     *   [rsp+16] prev
     *   [rsp+24] saved r15 ... [rsp+64] saved rbx
     */
    pushq %rdi
    pushq %rsi
    pushq %rdx

    /* Install distinct values derived from pattern. */
    movq %rdx, %rbx
    movq %rdx, %rbp
    xorq $0x11111111, %rbp
    movq %rdx, %r12
    xorq $0x22222222, %r12
    movq %rdx, %r13
    xorq $0x33333333, %r13
    movq %rdx, %r14
    xorq $0x44444444, %r14
    movq %rdx, %r15
    xorq $0x55555555, %r15

    movq 16(%rsp), %rdi
    movq 8(%rsp), %rsi
    call task_switch

    /* Compare the callee-saved values with their expected patterns. */
    movq 0(%rsp), %rdx
    xorl %eax, %eax

    cmpq %rdx, %rbx
    je 1f
    orq $1, %rax
1:
    movq %rdx, %rcx
    xorq $0x11111111, %rcx
    cmpq %rcx, %rbp
    je 2f
    orq $2, %rax
2:
    movq %rdx, %rcx
    xorq $0x22222222, %rcx
    cmpq %rcx, %r12
    je 3f
    orq $4, %rax
3:
    movq %rdx, %rcx
    xorq $0x33333333, %rcx
    cmpq %rcx, %r13
    je 4f
    orq $8, %rax
4:
    movq %rdx, %rcx
    xorq $0x44444444, %rcx
    cmpq %rcx, %r14
    je 5f
    orq $16, %rax
5:
    movq %rdx, %rcx
    xorq $0x55555555, %rcx
    cmpq %rcx, %r15
    je 6f
    orq $32, %rax
6:
    /* Discard pattern/next/prev, then restore the caller's registers. */
    addq $24, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    ret
.size arch_test_callee_saved, . - arch_test_callee_saved

.section .note.GNU-stack, "", @progbits
