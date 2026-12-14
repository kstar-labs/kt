#ifndef TASK_LAB_BARRIER_H
#define TASK_LAB_BARRIER_H

#include "arch.h"

#if ARCH_X86_64
#include "arch/x86_64/barrier.h"
#else
#error "Unsupported architecture"
#endif

#endif /* TASK_LAB_BARRIER_H */
