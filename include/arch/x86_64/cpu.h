#ifndef TASK_LAB_ARCH_X86_64_CPU_H
#define TASK_LAB_ARCH_X86_64_CPU_H

#include "arch/x86_64/msr.h"
#include "types.h"

struct cpu;

/*
 * Per-CPU base: IA32_GS_BASE points at the current struct cpu.  The first
 * field of that struct is a self-pointer (see include/cpu.h), so this_cpu()
 * can recover the pointer with a single GS-relative load.
 */
static inline void arch_set_gs_base(uintptr_t base)
{
    msr_write(MSR_IA32_GS_BASE, (uint64_t)base);
}

static inline struct cpu *this_cpu(void)
{
    struct cpu *self;

    __asm__ volatile("movq %%gs:0, %0" : "=r"(self)::"memory");
    return self;
}

static inline void arch_irq_disable(void)
{
    __asm__ volatile("cli" ::: "memory");
}

static inline void arch_irq_enable(void)
{
    __asm__ volatile("sti" ::: "memory");
}

static inline bool arch_irq_enabled(void)
{
    uint64_t flags;

    __asm__ volatile("pushfq; popq %0" : "=r"(flags)::"memory");
    return (flags & (1ULL << 9)) != 0;
}

/* Save RFLAGS and disable IF atomically for a scheduler/console critical section. */
static inline uint64_t arch_irq_save(void)
{
    uint64_t flags;

    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags)::"memory");
    return flags;
}

/* Restore the RFLAGS value returned by arch_irq_save(). */
static inline void arch_irq_restore(uint64_t flags)
{
    __asm__ volatile("pushq %0; popfq" ::"r"(flags) : "memory", "cc");
}

static inline void arch_cpu_relax(void)
{
    __asm__ volatile("pause" ::: "memory");
}

/* Halt with interrupts enabled.  The STI shadow makes the "sti; hlt" pair
 * safe when an interrupt is already pending. */
static inline void arch_irq_enable_and_halt(void)
{
    __asm__ volatile("sti; hlt" ::: "memory");
}

static inline uint64_t arch_read_cr2(void)
{
    uint64_t value;

    __asm__ volatile("movq %%cr2, %0" : "=r"(value));
    return value;
}

/* Unserialized timestamp counter read (low overhead, monotonic on x86_64). */
static inline uint64_t arch_read_tsc(void)
{
    uint32_t low;
    uint32_t high;

    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    return ((uint64_t)high << 32) | (uint64_t)low;
}

/* Trigger a software breakpoint in the current CPU.  Used by the IDT selftest. */
static inline void arch_breakpoint(void)
{
    __asm__ volatile("int3");
}

#endif /* TASK_LAB_ARCH_X86_64_CPU_H */
