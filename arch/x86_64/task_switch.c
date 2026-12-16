#include "arch/x86_64/switch.h"

#include "panic.h"
#include "kt/task.h"
#include "kt/types.h"

KT_STATIC_ASSERT(offsetof(struct kt_task, sp) == 0,
              "arch_context_switch stores prev->sp at offset 0");

extern void task_entry_trampoline(void);

void arch_task_init_context(struct kt_task *task)
{
    uint64_t *sp;

    if (task == NULL || task->stack_high == 0U || task->stack_low == 0U)
        panic("arch_task_init_context: invalid task stack");

    if ((task->stack_high & 0xFULL) != 0U)
        panic("arch_task_init_context: stack_high is not 16-byte aligned");

    if (task->stack_high - task->stack_low < 7U * sizeof(uint64_t))
        panic("arch_task_init_context: stack is too small");

    sp = (uint64_t *)task->stack_high;

    /*
     * 该顺序与 arch_context_switch() 中的压栈顺序完全相反，
     * 再加上 `ret` 会弹出的返回地址：
     *   r15, r14, r13, r12, rbx, rbp, 返回地址
     */
    *--sp = (uint64_t)(uintptr_t)task_entry_trampoline; /* 返回地址 */
    *--sp = 0U;                                        /* rbp */
    *--sp = 0U;                                        /* rbx */
    *--sp = (uint64_t)(uintptr_t)task;                  /* r12：任务指针 */
    *--sp = 0U;                                        /* r13 */
    *--sp = 0U;                                        /* r14 */
    *--sp = 0U;                                        /* r15 */

    task->sp = (uint64_t)(uintptr_t)sp;
}
