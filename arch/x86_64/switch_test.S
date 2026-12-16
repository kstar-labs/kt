/*
 * 上下文切换的确定性 callee-saved 寄存器测试。
 *
 * uint64_t arch_test_callee_saved(struct task *prev, struct task *next,
 *                                  uint64_t pattern);
 *
 * 将 pattern 派生的不同值装入 rbx、rbp、r12-r15，调用
 * kt_task_switch(prev, next)，切换返回后报告这些寄存器中哪些发生了
 * 变化。该辅助函数自身遵循 SysV ABI：它在设置这些模式值的前后
 * 保存并恢复调用者的 callee-saved 寄存器。
 */

.section .text
.code64
.extern kt_task_switch

.globl arch_test_callee_saved
.type arch_test_callee_saved, @function
arch_test_callee_saved:
    /* 保存调用者的 callee-saved 寄存器。 */
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    /*
     * 保存 prev/next/pattern。完成这些压栈后，栈对下面的调用是
     * 16 字节对齐的：
     *   [rsp+0]  pattern
     *   [rsp+8]  next
     *   [rsp+16] prev
     *   [rsp+24] 已保存的 r15 ... [rsp+64] 已保存的 rbx
     */
    pushq %rdi
    pushq %rsi
    pushq %rdx

    /* 装入由 pattern 派生的不同值。 */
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
    call kt_task_switch

    /* 将 callee-saved 的值与各自期望的模式比较。 */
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
    /* 丢弃 pattern/next/prev，然后恢复调用者的寄存器。 */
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
