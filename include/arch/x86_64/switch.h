#ifndef TASK_LAB_ARCH_X86_64_SWITCH_H
#define TASK_LAB_ARCH_X86_64_SWITCH_H

#include "types.h"

struct task;

/*
 * Save the current x86_64 callee-saved context into prev->sp, restore
 * next->sp, and return into the resumed/new task.
 *
 * The switch asserts nothing itself; task_switch() in kernel/task.c
 * enforces the state and interrupt contracts.
 */
void arch_context_switch(struct task *prev, struct task *next);

/*
 * Build the initial stack frame for a new task.
 *
 * Frame at task->stack_high (from low to high):
 *   r15, r14, r13, r12, rbx, rbp, return-address
 * where return-address is task_entry_trampoline and r12 holds the task
 * pointer.  The trampoline moves r12 to rdi, verifies 16-byte stack
 * alignment, and calls task_bootstrap().
 */
void arch_task_init_context(struct task *task);

/*
 * Selftest helper: set the callee-saved GPRs to pattern-derived values,
 * call task_switch(prev, next), and return a bitmask of registers that
 * changed while switched away (0 means all were preserved).
 *
 * Bit 0: rbx, 1: rbp, 2: r12, 3: r13, 4: r14, 5: r15.
 */
uint64_t arch_test_callee_saved(struct task *prev, struct task *next,
                                uint64_t pattern);

#endif /* TASK_LAB_ARCH_X86_64_SWITCH_H */
