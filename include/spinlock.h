#ifndef TASK_LAB_SPINLOCK_H
#define TASK_LAB_SPINLOCK_H

#include "arch.h"
#include "types.h"

/*
 * Spinlock object.  IRQ flags are deliberately NOT part of the lock:
 * with irqsave they are saved in a caller-local variable, so matching one
 * CPU's unlock with another CPU's saved flags is impossible.  The lock word
 * is the only member.
 */
typedef struct spinlock {
    uint32_t lock;
} spinlock_t;

#define SPINLOCK_INIT { .lock = 0U }

static inline void spinlock_init(spinlock_t *lock)
{
    lock->lock = 0U;
}

#if ARCH_X86_64
#include "arch/x86_64/spin_lock_impl.h"
#else
#error "Unsupported architecture"
#endif

#endif /* TASK_LAB_SPINLOCK_H */
