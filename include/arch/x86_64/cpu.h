#ifndef TASK_LAB_ARCH_X86_64_CPU_H
#define TASK_LAB_ARCH_X86_64_CPU_H

#include "types.h"

/* Trigger a software breakpoint in the current CPU.  Used by the IDT selftest. */
static inline void arch_breakpoint(void)
{
    __asm__ volatile("int3");
}

#endif /* TASK_LAB_ARCH_X86_64_CPU_H */
