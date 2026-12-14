#include "arch/x86_64/switch.h"

#include "panic.h"
#include "task.h"
#include "types.h"

extern void task_entry_trampoline(void);

void arch_task_init_context(struct task *task)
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
     * This order is the exact reverse of the pushes in
     * arch_context_switch(), plus the return address that `ret` consumes:
     *   r15, r14, r13, r12, rbx, rbp, return-address
     */
    *--sp = (uint64_t)(uintptr_t)task_entry_trampoline; /* return address */
    *--sp = 0U;                                        /* rbp */
    *--sp = 0U;                                        /* rbx */
    *--sp = (uint64_t)(uintptr_t)task;                  /* r12: task pointer */
    *--sp = 0U;                                        /* r13 */
    *--sp = 0U;                                        /* r14 */
    *--sp = 0U;                                        /* r15 */

    task->sp = (uint64_t)(uintptr_t)sp;
}
