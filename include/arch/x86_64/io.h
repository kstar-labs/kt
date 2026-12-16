#ifndef TASK_LAB_ARCH_X86_64_IO_H
#define TASK_LAB_ARCH_X86_64_IO_H

#include "kt/types.h"

/*
 * x86 端口 I/O。手写汇编只允许出现在 arch/x86_64 下；本头文件是
 * 这组少量端口操作的边界。
 */
static inline void outb(uint16_t port, uint8_t value)
{
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void outl(uint16_t port, uint32_t value)
{
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

#endif /* TASK_LAB_ARCH_X86_64_IO_H */
