#ifndef TASK_LAB_ATOMIC_H
#define TASK_LAB_ATOMIC_H

#include "types.h"

/*
 * Small cross-CPU synchronization helpers.  Plain per-CPU state needs no
 * atomics; fields published between CPUs (online, self_ok, counters) do.
 */
static inline void atomic_store_release_u32(uint32_t *ptr, uint32_t value)
{
    __atomic_store_n(ptr, value, __ATOMIC_RELEASE);
}

static inline uint32_t atomic_load_acquire_u32(const uint32_t *ptr)
{
    return __atomic_load_n(ptr, __ATOMIC_ACQUIRE);
}

static inline uint32_t atomic_fetch_add_u32(uint32_t *ptr, uint32_t value)
{
    return __atomic_fetch_add(ptr, value, __ATOMIC_RELAXED);
}

static inline uint32_t atomic_exchange_u32(uint32_t *ptr, uint32_t value)
{
    return __atomic_exchange_n(ptr, value, __ATOMIC_ACQ_REL);
}

#endif /* TASK_LAB_ATOMIC_H */
