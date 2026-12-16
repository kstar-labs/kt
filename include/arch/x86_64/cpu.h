#ifndef TASK_LAB_ARCH_X86_64_CPU_H
#define TASK_LAB_ARCH_X86_64_CPU_H

#include "arch/x86_64/msr.h"
#include "kt/types.h"

struct kt_cpu;

/*
 * per-CPU 基址：IA32_GS_BASE 指向当前的 struct kt_cpu。该结构体的第一个
 * 字段是指向自身的指针（见 include/cpu.h），因此 this_cpu() 只需一次
 * GS 相对加载就能恢复该指针。
 */
static inline void arch_set_gs_base(uintptr_t base)
{
    msr_write(MSR_IA32_GS_BASE, (uint64_t)base);
}

static inline struct kt_cpu *this_cpu(void)
{
    struct kt_cpu *self;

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

static inline bool arch_irq_flags_enabled(uint64_t flags)
{
    return (flags & (1ULL << 9)) != 0;
}

static inline bool arch_irq_enabled(void)
{
    uint64_t flags;

    __asm__ volatile("pushfq; popq %0" : "=r"(flags)::"memory");
    return arch_irq_flags_enabled(flags);
}

/* 为调度器/console 临界区原子地保存 RFLAGS 并关闭 IF。 */
static inline uint64_t arch_irq_save(void)
{
    uint64_t flags;

    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags)::"memory");
    return flags;
}

/* 恢复 arch_irq_save() 返回的 RFLAGS 值。 */
static inline void arch_irq_restore(uint64_t flags)
{
    __asm__ volatile("pushq %0; popfq" ::"r"(flags) : "memory", "cc");
}

static inline void arch_cpu_relax(void)
{
    __asm__ volatile("pause" ::: "memory");
}

/* 在开中断状态下停机。STI shadow 保证中断已经挂起时 "sti; hlt" 组合
 * 仍然安全。 */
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

/* 未序列化的时间戳计数器读取（开销低，在 x86_64 上单调递增）。 */
static inline uint64_t arch_read_tsc(void)
{
    uint32_t low;
    uint32_t high;

    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    return ((uint64_t)high << 32) | (uint64_t)low;
}

/* 在当前 CPU 上触发软件断点。供 IDT selftest 使用。 */
static inline void arch_breakpoint(void)
{
    __asm__ volatile("int3");
}

#endif /* TASK_LAB_ARCH_X86_64_CPU_H */
