#ifndef TASK_LAB_ARCH_X86_64_MSR_H
#define TASK_LAB_ARCH_X86_64_MSR_H

#include "kt/types.h"

#define MSR_IA32_APIC_BASE 0x0000001BU
#define MSR_IA32_TSC_DEADLINE 0x000006E0U
#define MSR_IA32_GS_BASE   0xC0000101U

static inline uint64_t msr_read(uint32_t msr)
{
    uint32_t low;
    uint32_t high;

    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return ((uint64_t)high << 32) | (uint64_t)low;
}

static inline void msr_write(uint32_t msr, uint64_t value)
{
    uint32_t low = (uint32_t)value;
    uint32_t high = (uint32_t)(value >> 32);

    __asm__ volatile("wrmsr" ::"c"(msr), "a"(low), "d"(high) : "memory");
}

#endif /* TASK_LAB_ARCH_X86_64_MSR_H */
