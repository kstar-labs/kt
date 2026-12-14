#ifndef TASK_LAB_CPU_H
#define TASK_LAB_CPU_H

#include "arch.h"
#include "types.h"

#if ARCH_X86_64
#include "arch/x86_64/cpu.h"
#else
#error "Unsupported architecture"
#endif

/*
 * Per-CPU control block.
 *
 * `self` MUST be the first member: this_cpu() reads the pointer stored at
 * GS:0, and IA32_GS_BASE points at this object.  The fields that are read
 * by other CPUs go through include/atomic.h; per-CPU state itself must
 * never be replaced by a global variable.
 */
#define MAX_CPUS 8U

struct cpu {
    struct cpu *self;
    uint32_t cpu_index;
    uint32_t apic_id;

    uint32_t online;
    uint32_t self_ok;
    uint32_t ipi_count;
    uint32_t spurious_count;
    uint32_t idle_count;
    uint32_t breakpoint_count;
};

extern struct cpu cpus[MAX_CPUS];

/* Establish GS-based per-CPU addressing for the calling CPU. */
void cpu_init_local(uint32_t cpu_index);

/* Finish BSP setup after the IDT is loaded (LAPIC, APIC ID, online). */
void cpu_init_bsp(void);

/* Never returns: enable interrupts and wait in the per-CPU idle loop. */
NORETURN void cpu_idle_loop(void);

#endif /* TASK_LAB_CPU_H */
