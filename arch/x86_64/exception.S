/*
 * x86_64 trap entry stubs and the shared IDT handler prologue.
 *
 * Every vector has a stub.  Exceptions that push an error code use
 * ISR_ERR; all others push a dummy 0 first.  The shared entry then saves
 * GPRs in the order expected by struct trap_frame (include/trap.h), calls
 * trap_dispatch() and returns with IRETQ.
 */

.section .text
.code64
.extern trap_dispatch
.extern trap_return_check

/*
 * Error-code vectors: #DF(8), #TS(10), #NP(11), #SS(12), #GP(13),
 * #PF(14), #AC(17), #CP(21), #VC(29), #SX(30).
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
    /* Push GPRs so the resulting layout matches struct trap_frame. */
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
     * The C handler expects a 16-byte aligned stack.  Save the untrimmed
     * frame pointer in RBP (callee-saved), align down, call, then restore.
     * The interrupted RBP itself is already saved in the trap frame.
     */
    movq %rsp, %rbp
    andq $-16, %rsp
    movq %rbp, %rdi
    call trap_dispatch

    /*
     * Trap-return scheduling hook.  The timer ISR only sets need_resched;
     * this runs after the handler returns and before the trap frame is
     * unwound.  A context switch here leaves the trap frame on the task's
     * stack and resumes at the instruction after this call.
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

    /* Drop the vector number and error code pushed by the stub/CPU. */
    addq $16, %rsp
    iretq

.section .note.GNU-stack, "", @progbits
