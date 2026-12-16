#ifndef TASK_LAB_MMIO_H
#define TASK_LAB_MMIO_H

#include "barrier.h"
#include "kt/types.h"

static inline uint32_t mmio_read32(const volatile void *addr)
{
    uint32_t value;

    barrier_data();
    value = *(const volatile uint32_t *)addr;
    barrier_data();
    return value;
}

static inline void mmio_write32(volatile void *addr, uint32_t value)
{
    barrier_data();
    *(volatile uint32_t *)addr = value;
    barrier_data();
}

#endif /* TASK_LAB_MMIO_H */
