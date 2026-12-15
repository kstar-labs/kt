#ifndef TASK_LAB_ARCH_X86_64_BARRIER_H
#define TASK_LAB_ARCH_X86_64_BARRIER_H

/*
 * x86 采用强内存模型。barrier_data() 是围绕普通内存访问使用的编译器
 * 屏障；barrier_sync() 还会发出 MFENCE，适用于设备/MMIO 顺序敏感的
 * 场景。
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
