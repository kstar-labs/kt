#ifndef TASK_LAB_WAIT_H
#define TASK_LAB_WAIT_H

#include "kt/atomic.h"
#include "delay.h"
#include "kt/types.h"

/*
 * BSP 启动期等待辅助函数：采样由另一个 CPU 发布的字段，并在 timeout_ms
 * 后超时（由 arch_delay_ms 计量）。它不是调度器睡眠，不得从中断处理程序或
 * AP 中调用。
 */
static inline bool wait_u32_at_least(const uint32_t *field, uint32_t target,
                                     uint32_t timeout_ms)
{
    for (uint32_t elapsed = 0; elapsed < timeout_ms; elapsed++) {
        if (kt_atomic_load_acquire_u32(field) >= target)
            return true;
        arch_delay_ms(1);
    }
    return kt_atomic_load_acquire_u32(field) >= target;
}

#endif /* TASK_LAB_WAIT_H */
