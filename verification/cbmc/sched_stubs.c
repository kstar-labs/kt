#include "kt/host.h"
#include "kt/hrtimer.h"
#include "kt/kernel_cpu.h"
#include "kt/kernel_port.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/types.h"

/*
 * Scheduler CBMC stubs. This file deliberately does not define
 * kt_sched_current(), which is provided by kernel/sched/sched.c in this
 * harness. Task/port/IPI behavior is modeled only as far as needed by the
 * initialization, tick, current and kick paths.
 */

struct kt_cpu kt_cpus[KT_MAX_CPUS];
uint32_t cbmc_ipi_count;
uint32_t cbmc_sleep_tick_count;

struct kt_task cbmc_ready_task;

static struct kt_task *cbmc_rt_pick_next(struct kt_cpu *cpu)
{
    (void)cpu;
    return NULL;
}

static struct kt_task *cbmc_fair_pick_next(struct kt_cpu *cpu)
{
    (void)cpu;
    return &cbmc_ready_task;
}

static void cbmc_fair_enqueue(struct kt_cpu *cpu, struct kt_task *task)
{
    (void)cpu;
    task->sched.on_rq = true;
}

static void cbmc_fair_dequeue(struct kt_cpu *cpu, struct kt_task *task)
{
    (void)cpu;
    task->sched.on_rq = false;
}

static struct kt_task *cbmc_idle_pick_next(struct kt_cpu *cpu)
{
    (void)cpu;
    return NULL;
}

const struct kt_sched_class kt_sched_class_idle = {
    .name = "idle", .pick_next = cbmc_idle_pick_next,
};
const struct kt_sched_class kt_sched_class_fair = {
    .name = "fair",
    .enqueue = cbmc_fair_enqueue,
    .dequeue = cbmc_fair_dequeue,
    .pick_next = cbmc_fair_pick_next,
};
const struct kt_sched_class kt_sched_class_rt = {
    .name = "rt", .pick_next = cbmc_rt_pick_next,
};

KT_NORETURN void kt_host_panic(const char *fmt, ...)
{
    (void)fmt;
    __CPROVER_assert(0, "kt_host_panic");
    for (;;) {
    }
}

void kt_spinlock_init(kt_spinlock_t *lock)
{
    lock->lock = 0U;
}

void kt_spin_lock(kt_spinlock_t *lock)
{
    lock->lock = 1U;
}

void kt_spin_unlock(kt_spinlock_t *lock)
{
    lock->lock = 0U;
}

void kt_spin_lock_irqsave(kt_spinlock_t *lock, uint64_t *flags)
{
    *flags = 0U;
    lock->lock = 1U;
}

void kt_spin_unlock_irqrestore(kt_spinlock_t *lock, uint64_t flags)
{
    (void)flags;
    lock->lock = 0U;
}

uint64_t kt_port_irq_save(void)
{
    return 0U;
}

void kt_port_irq_restore(uint64_t flags)
{
    (void)flags;
}

bool kt_port_irq_enabled(void)
{
    return false;
}

bool kt_port_in_irq_context(void)
{
    return false;
}

struct kt_cpu *kt_port_this_cpu(void)
{
    return &kt_cpus[0];
}

void kt_port_send_resched_ipi(uint32_t cpu_index)
{
    (void)cpu_index;
    cbmc_ipi_count++;
}

uint32_t kt_sched_choose_cpu_unpinned(void)
{
    return 0U;
}

void kt_task_sleep_tick(void)
{
    cbmc_sleep_tick_count++;
}

void kt_task_exit_ready(struct kt_task *task)
{
    (void)task;
}

void kt_task_switch_raw(struct kt_task *prev, struct kt_task *next)
{
    (void)prev;
    (void)next;
}

void kt_hrtimer_cancel_locked(struct kt_cpu *cpu, struct kt_task *task)
{
    (void)cpu;
    (void)task;
}
