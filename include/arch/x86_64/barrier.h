#ifndef TASK_LAB_ARCH_X86_64_BARRIER_H
#define TASK_LAB_ARCH_X86_64_BARRIER_H

/*
 * x86 has a strong memory model.  barrier_data() is the compiler barrier
 * used around ordinary memory accesses; barrier_sync() also emits MFENCE
 * for places where device/MMIO ordering matters.
 */
static inline void barrier_data(void)
{
    __asm__ volatile("" ::: "memory");
}

static inline void barrier_sync(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

#endif /* TASK_LAB_ARCH_X86_64_BARRIER_H */
