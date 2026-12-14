#ifndef TASK_LAB_WAIT_H
#define TASK_LAB_WAIT_H

#include "atomic.h"
#include "delay.h"
#include "types.h"

/*
 * BSP boot-time wait helper: sample a field published by another CPU and
 * time out after timeout_ms (measured by arch_delay_ms).  It is not a
 * scheduler sleep and must not be called from an interrupt handler or an AP.
 */
static inline bool wait_u32_at_least(const uint32_t *field, uint32_t target,
                                     uint32_t timeout_ms)
{
    for (uint32_t elapsed = 0; elapsed < timeout_ms; elapsed++) {
        if (atomic_load_acquire_u32(field) >= target)
            return true;
        arch_delay_ms(1);
    }
    return atomic_load_acquire_u32(field) >= target;
}

#endif /* TASK_LAB_WAIT_H */
