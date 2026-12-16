/*
 * x86_64 任务上下文切换与新任务 trampoline。
 *
 * 该切换只保存/恢复 SysV callee-saved GPR 与 RSP，因为它是通过
 * 普通 C 函数调用边界进出的。完整寄存器状态由 trap frame 负责
 * （阶段 4 之前尚未实现）。
 */

.section .text
.code64
.extern kt_task_bootstrap

.globl arch_context_switch
.type arch_context_switch, @function
arch_context_switch:
    /* rdi = prev，rsi = next；prev->sp 位于偏移 0。 */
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
 * 新任务开始执行时，由 arch_context_switch 末尾的 `ret` 进入此处。
 * 构造好的栈帧让进入时 RSP 保持 16 字节对齐，并把任务指针放在
 * R12。随后通过普通 C 调用启动 kt_task_bootstrap()。
 */
.globl task_entry_trampoline
.type task_entry_trampoline, @function
task_entry_trampoline:
    testq $0xF, %rsp
    jz 1f
    ud2
1:
    movq %r12, %rdi
    call kt_task_bootstrap

    /* kt_task_bootstrap 从不返回；执行到这里就是致命 bug。 */
2:
    cli
    hlt
    jmp 2b
.size task_entry_trampoline, . - task_entry_trampoline

.section .note.GNU-stack, "", @progbits
