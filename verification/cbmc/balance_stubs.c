#include "kt/host.h"
#include "kt/kernel_cpu.h"
#include "kt/kernel_port.h"
#include "kt/rt_mutex.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"
#include "sched_internal.h"

struct kt_cpu kt_cpus[KT_MAX_CPUS];
uint32_t cbmc_local_cpu;
uint32_t cbmc_balance_ticks[KT_MAX_CPUS];
uint32_t cbmc_balance_kick_count;

KT_NORETURN void kt_host_panic(const char *fmt, ...)
{
    (void)fmt;
    __CPROVER_assert(0, "kt_host_panic");
    for (;;) {
    }
}

uint64_t kt_port_irq_save(void)
{
    return 1U;
}

void kt_port_irq_restore(uint64_t flags)
{
    (void)flags;
}

bool kt_port_irq_enabled(void)
{
    return false;
}

bool kt_port_irq_flags_enabled(uint64_t flags)
{
    return (flags & 1U) != 0U;
}

bool kt_port_in_irq_context(void)
{
    return false;
}

struct kt_cpu *kt_port_this_cpu(void)
{
    return &kt_cpus[cbmc_local_cpu];
}

void kt_spin_lock(kt_spinlock_t *lock)
{
    lock->lock = 1U;
}

void kt_spin_unlock(kt_spinlock_t *lock)
{
    lock->lock = 0U;
}

void kt_sched_lock_cpu_pair(struct kt_cpu *a, struct kt_cpu *b,
                            struct sched_cpu_pair_lock *lock)
{
    lock->first = a;
    lock->second = a == b ? NULL : b;
    lock->flags = 0U;
}

void kt_sched_unlock_cpu_pair(struct sched_cpu_pair_lock *lock)
{
    (void)lock;
}

void kt_sched_kick_cpu(struct kt_cpu *cpu)
{
    (void)cpu;
    cbmc_balance_kick_count++;
}

void kt_sched_class_enqueue_locked(struct kt_cpu *cpu, struct kt_task *task)
{
    task->sched.class->enqueue(cpu, task);
}

void kt_sched_class_dequeue_locked(struct kt_cpu *cpu, struct kt_task *task)
{
    task->sched.class->dequeue(cpu, task);
}

bool kt_rt_mutex_task_is_waiting(struct kt_task *task)
{
    (void)task;
    return false;
}

uint32_t kt_timer_ticks_of(uint32_t cpu_index)
{
    return cbmc_balance_ticks[cpu_index];
}
