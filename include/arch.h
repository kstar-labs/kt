#ifndef TASK_LAB_ARCH_H
#define TASK_LAB_ARCH_H

#if defined(__x86_64__)
#define ARCH_X86_64 1
#else
#error "task-lab supports x86_64 only"
#endif

#endif /* TASK_LAB_ARCH_H */
