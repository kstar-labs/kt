/*
 * x86_64 trap 入口桩与共享 IDT 处理程序序言。
 *
 * 每个向量都有一个桩。会压入错误码的异常使用 ISR_ERR；其余异常
 * 先压入一个占位 0。共享入口随后按 struct trap_frame（include/trap.h）
 * 期望的顺序保存 GPR，调用 trap_dispatch()，并用 IRETQ 返回。
 */

.section .text
.code64
.extern trap_dispatch
.extern trap_return_check

/*
 * 带错误码的向量：#DF(8)、#TS(10)、#NP(11)、#SS(12)、#GP(13)、
 * #PF(14)、#AC(17)、#CP(21)、#VC(29)、#SX(30)。
 */
.altmacro
.macro gen_stub n
    .balign 16
    .globl isr_\n
    .type isr_\n, @function
isr_\n:
    .if (\n == 8) || (\n == 10) || (\n == 11) || (\n == 12) || (\n == 13) || (\n == 14) || (\n == 17) || (\n == 21) || (\n == 29) || (\n == 30)
        pushq $\n
    .else
        pushq $0
        pushq $\n
    .endif
    jmp isr_common
.endm

.macro table_entry n
    .quad isr_\n
.endm

.set vector_index, 0
.rept 256
    gen_stub %vector_index
    .set vector_index, vector_index + 1
.endr

.section .rodata
.balign 8
.globl isr_stub_table
.type isr_stub_table, @object
isr_stub_table:
.set vector_index, 0
.rept 256
    table_entry %vector_index
    .set vector_index, vector_index + 1
.endr
.size isr_stub_table, . - isr_stub_table

.section .text
.balign 16
.globl isr_common
.type isr_common, @function
isr_common:
    /* 压入 GPR，使最终布局与 struct trap_frame 一致。 */
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    /*
     * C 处理程序期望栈按 16 字节对齐。把对齐前的栈指针（帧指针）保存
     * 到 RBP（callee-saved），向下对齐、调用，然后恢复。被中断的
     * RBP 本身已经保存在 trap frame 中。
     */
    movq %rsp, %rbp
    andq $-16, %rsp
    movq %rbp, %rdi
    call trap_dispatch

    /*
     * trap 返回时的调度挂钩。定时器 ISR 只设置 need_resched；
     * 这里在处理程序返回后、trap frame 退栈前执行。此处若发生
     * 上下文切换，trap frame 会留在任务的栈上，恢复时从本次
     * 调用的下一条指令继续。
     */
    call trap_return_check
    movq %rbp, %rsp

    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax

    /* 丢弃桩/CPU 压入的向量号和错误码。 */
    addq $16, %rsp
    iretq

.section .note.GNU-stack, "", @progbits
