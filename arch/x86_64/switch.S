/*
 * x86_64 task context switch and new-task trampoline.
 *
 * The switch saves/restores only the SysV callee-saved GPRs and RSP, because
 * it is entered and left through a normal C function call boundary.  The
 * trap frame (not implemented until phase 4) owns full register state.
 */

.section .text
.code64
.extern task_bootstrap

.globl arch_context_switch
.type arch_context_switch, @function
arch_context_switch:
    /* rdi = prev, rsi = next; prev->sp is at offset 0. */
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movq %rsp, (%rdi)
    movq (%rsi), %rsp

    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret
.size arch_context_switch, . - arch_context_switch

/*
 * Entered by the `ret` at the end of arch_context_switch when a new task
 * starts.  The fabricated frame leaves RSP 16-byte aligned here and puts
 * the task pointer in R12.  A normal C call then starts task_bootstrap().
 */
.globl task_entry_trampoline
.type task_entry_trampoline, @function
task_entry_trampoline:
    testq $0xF, %rsp
    jz 1f
    ud2
1:
    movq %r12, %rdi
    call task_bootstrap

    /* task_bootstrap never returns; hitting this is a fatal bug. */
2:
    cli
    hlt
    jmp 2b
.size task_entry_trampoline, . - task_entry_trampoline

.section .note.GNU-stack, "", @progbits
