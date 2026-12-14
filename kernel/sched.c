#include "sched.h"

#include "atomic.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "sched_class.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"
#include "trap.h"
#include "types.h"

/*
 * Class priority order.  Phase 7a has fair before idle; phase 8 will insert
 * the RT class ahead of fair without changing sched_schedule()'s selection
 * loop or either class implementation.
 */
static const struct sched_class *const sched_classes[] = {
    &sched_class_fair,
    &sched_class_idle,
};

static void sched_class_enqueue_locked(struct cpu *cpu, struct task *task)
{
    if (cpu == NULL || task == NULL)
        panic("sched_class_enqueue: null cpu/task");
    if (task->sched_class == NULL)
        panic("sched_class_enqueue: task %u has no class", task->id);
    if (task->cpu_affinity != cpu->cpu_index)
        panic("sched_class_enqueue: task %u affinity %u, cpu %u", task->id,
              task->cpu_affinity, cpu->cpu_index);
    if (task == cpu->idle_task)
        panic("sched_class_enqueue: idle task");
    if (task->on_rq)
        panic("sched_class_enqueue: task %u is already on a run queue",
              task->id);
    if (task->state != TASK_STATE_READY)
        panic("sched_class_enqueue: task %u is not READY", task->id);

    task->sched_class->enqueue(cpu, task);
    if (!task->on_rq)
        panic("sched_class_enqueue: class '%s' did not queue task %u",
              task->sched_class->name, task->id);
}

static void sched_class_dequeue_locked(struct cpu *cpu, struct task *task)
{
    if (cpu == NULL || task == NULL)
        panic("sched_class_dequeue: null cpu/task");
    if (task->sched_class == NULL)
        panic("sched_class_dequeue: task %u has no class", task->id);
    if (!task->on_rq)
        panic("sched_class_dequeue: task %u is not queued", task->id);

    task->sched_class->dequeue(cpu, task);
    if (task->on_rq)
        panic("sched_class_dequeue: class '%s' did not dequeue task %u",
              task->sched_class->name, task->id);
}

static struct task *sched_pick_next_locked(struct cpu *cpu)
{
    for (uint32_t i = 0U; i < ARRAY_SIZE(sched_classes); i++) {
        struct task *task = sched_classes[i]->pick_next(cpu);

        if (task != NULL)
            return task;
    }
    panic("sched_pick_next: no scheduler class returned a task");
    return NULL;
}

static void sched_kick_cpu(struct cpu *cpu)
{
    if (cpu == this_cpu())
        return;
    if (!cpu->online)
        return;
    lapic_send_ipi(cpu->apic_id, (uint8_t)TRAP_VECTOR_RESCHED);
}

void sched_init(struct task *idle_task)
{
    struct cpu *cpu = this_cpu();

    if (arch_irq_enabled())
        panic("sched_init: interrupts must be disabled");
    if (idle_task == NULL)
        panic("sched_init: null idle task");
    if (cpu->current != NULL || cpu->idle_task != NULL)
        panic("sched_init: scheduler already initialized on cpu %u",
              cpu->cpu_index);
    if (idle_task->state != TASK_STATE_RUNNING)
        panic("sched_init: idle task %u is not RUNNING", idle_task->id);
    if (idle_task->cpu_affinity != cpu->cpu_index)
        panic("sched_init: idle task affinity %u != cpu %u",
              idle_task->cpu_affinity, cpu->cpu_index);
    if (idle_task->sched_class != &sched_class_idle)
        panic("sched_init: idle task %u is not in the idle class",
              idle_task->id);

    spinlock_init(&cpu->rq_lock);
    list_init(&cpu->runq);
    list_init(&cpu->sleepq);
    cpu->current = idle_task;
    cpu->idle_task = idle_task;
    idle_task->on_cpu = true;
    idle_task->on_rq = false;
    idle_task->wake_pending = false;
}

struct task *sched_current(void)
{
    return this_cpu()->current;
}

void sched_enqueue(struct task *task)
{
    struct cpu *target;
    uint64_t flags;
    bool kick = false;

    if (task == NULL)
        panic("sched_enqueue: null task");
    if (task->cpu_affinity >= CONFIG_SMP_CPUS)
        panic("sched_enqueue: task %u invalid affinity %u", task->id,
              task->cpu_affinity);
    target = &cpus[task->cpu_affinity];
    if (target->idle_task == NULL)
        panic("sched_enqueue: cpu %u scheduler not initialized",
              target->cpu_index);
    if (!target->online)
        panic("sched_enqueue: cpu %u is offline", target->cpu_index);

    flags = arch_irq_save();
    spin_lock(&target->rq_lock);
    if (task == target->current)
        panic("sched_enqueue: cannot queue current task %u", task->id);
    if (task->on_cpu)
        panic("sched_enqueue: task %u is still on_cpu", task->id);
    if (task->state != TASK_STATE_READY)
        panic("sched_enqueue: task %u is not READY", task->id);
    if (task->on_rq)
        panic("sched_enqueue: task %u is already queued", task->id);

    sched_class_enqueue_locked(target, task);
    atomic_store_release_u32(&target->need_resched, 1U);
    kick = target != this_cpu();
    spin_unlock(&target->rq_lock);
    arch_irq_restore(flags);

    if (kick)
        sched_kick_cpu(target);
}

bool sched_wake_locked(struct cpu *cpu, struct task *task)
{
    if (cpu == NULL || task == NULL)
        panic("sched_wake_locked: null cpu/task");
    if (task->cpu_affinity != cpu->cpu_index)
        panic("sched_wake_locked: task %u affinity mismatch", task->id);
    if (task->state != TASK_STATE_BLOCKED)
        return false;

    if (task->wait_timed) {
        if (!list_contains(&cpu->sleepq, &task->sleep_node))
            panic("sched_wake_locked: timed task %u is not in sleepq",
                  task->id);
        list_delete(&cpu->sleepq, &task->sleep_node);
        task->wait_timed = false;
        task->wait_deadline = 0U;
    }

    if (task->on_cpu) {
        if (task != cpu->current)
            panic("sched_wake_locked: on_cpu task %u is not current", task->id);
        task->wake_pending = true;
    } else {
        task->wake_pending = false;
        task->state = TASK_STATE_READY;
        sched_class_enqueue_locked(cpu, task);
    }
    atomic_store_release_u32(&cpu->need_resched, 1U);
    return true;
}

void sched_unblock(struct task *task)
{
    struct cpu *target;
    uint64_t flags;
    bool woke;
    bool kick = false;

    if (task == NULL)
        panic("sched_unblock: null task");
    if (task->cpu_affinity >= CONFIG_SMP_CPUS)
        panic("sched_unblock: task %u invalid affinity %u", task->id,
              task->cpu_affinity);
    target = &cpus[task->cpu_affinity];
    if (target->idle_task == NULL)
        panic("sched_unblock: cpu %u scheduler not initialized",
              target->cpu_index);
    if (!target->online)
        panic("sched_unblock: cpu %u is offline", target->cpu_index);

    flags = arch_irq_save();
    spin_lock(&target->rq_lock);
    woke = sched_wake_locked(target, task);
    kick = woke && target != this_cpu();
    spin_unlock(&target->rq_lock);
    arch_irq_restore(flags);

    if (kick)
        sched_kick_cpu(target);
}

/*
 * Timer tick accounting.  Runs in timer IRQ context and never schedules;
 * the caller still sets need_resched and the trap-return path switches.
 */
void sched_tick(void)
{
    struct cpu *cpu = this_cpu();
    struct task *cur;
    uint64_t flags;

    if (cpu->idle_task == NULL)
        return;

    flags = arch_irq_save();
    spin_lock(&cpu->rq_lock);
    cur = cpu->current;
    if (cur != NULL && cur->state == TASK_STATE_RUNNING &&
        cur->sched_class != NULL && cur->sched_class->tick != NULL)
        cur->sched_class->tick(cpu, cur);
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);
}

bool task_set_weight(struct task *task, uint32_t weight)
{
    struct cpu *target;
    uint64_t flags;

    if (task == NULL)
        panic("task_set_weight: null task");
    if (weight < SCHED_WEIGHT_MIN || weight > SCHED_WEIGHT_MAX)
        panic("task_set_weight: invalid weight %u", weight);
    if (task->sched_class != &sched_class_fair)
        return false;
    if (task->cpu_affinity >= CONFIG_SMP_CPUS)
        return false;

    target = &cpus[task->cpu_affinity];
    if (target->idle_task == NULL || !target->online)
        return false;

    flags = arch_irq_save();
    spin_lock(&target->rq_lock);
    task->weight = weight;
    spin_unlock(&target->rq_lock);
    arch_irq_restore(flags);
    return true;
}

bool task_set_affinity(struct task *task, uint32_t cpu)
{
    struct cpu *source;
    struct cpu *target;
    struct cpu *first;
    struct cpu *second;
    uint32_t old_cpu;
    uint64_t flags;
    bool kick = false;
    bool ok = false;

    if (task == NULL)
        panic("task_set_affinity: null task");
    if (cpu >= CONFIG_SMP_CPUS)
        return false;
    old_cpu = task->cpu_affinity;
    if (old_cpu >= CONFIG_SMP_CPUS)
        return false;

    source = &cpus[old_cpu];
    target = &cpus[cpu];
    if (source->idle_task == NULL || target->idle_task == NULL)
        return false;
    if (!source->online || !target->online)
        return false;
    if (task == source->idle_task || task->sched_class == &sched_class_idle)
        return false;
    if (old_cpu == cpu)
        return true;

    /* Lock two rq_locks in canonical CPU order to avoid ABBA deadlock. */
    first = source;
    second = target;
    if (second->cpu_index < first->cpu_index) {
        first = target;
        second = source;
    }

    flags = arch_irq_save();
    spin_lock(&first->rq_lock);
    spin_lock(&second->rq_lock);

    if (task->cpu_affinity != old_cpu) {
        /* A concurrent affinity change won; do not migrate stale state. */
        goto out;
    }
    if (task->on_cpu || task->state == TASK_STATE_RUNNING)
        goto out;

    if (task->state == TASK_STATE_READY) {
        if (task->on_rq) {
            sched_class_dequeue_locked(source, task);
            task->cpu_affinity = cpu;
            sched_class_enqueue_locked(target, task);
            atomic_store_release_u32(&target->need_resched, 1U);
            kick = true;
        } else {
            task->cpu_affinity = cpu;
        }
        ok = true;
    } else if (task->state == TASK_STATE_BLOCKED) {
        if (task->wait_timed) {
            uint32_t source_now;
            uint32_t target_now;
            uint32_t remaining = 0U;

            if (!list_contains(&source->sleepq, &task->sleep_node))
                panic("task_set_affinity: task %u timeout not in source sleepq",
                      task->id);

            /*
             * timer_ticks are per-CPU and their origins are not synchronized.
             * Preserve the remaining wall time by rebasing the absolute
             * deadline into the target CPU's tick domain.
             */
            source_now = atomic_load_acquire_u32(&source->timer_ticks);
            if (!timer_tick_reached(source_now, task->wait_deadline))
                remaining = task->wait_deadline - source_now;
            target_now = atomic_load_acquire_u32(&target->timer_ticks);

            list_delete(&source->sleepq, &task->sleep_node);
            if (list_contains(&target->sleepq, &task->sleep_node))
                panic("task_set_affinity: task %u already in target sleepq",
                      task->id);
            list_insert_last(&target->sleepq, &task->sleep_node);
            task->wait_deadline = target_now + remaining;
        }
        task->cpu_affinity = cpu;
        ok = true;
    }

out:
    spin_unlock(&second->rq_lock);
    spin_unlock(&first->rq_lock);
    arch_irq_restore(flags);

    if (kick)
        sched_kick_cpu(target);
    return ok;
}

void sched_yield(void)
{
    sched_schedule();
}

void sched_schedule(void)
{
    uint64_t flags = arch_irq_save();
    struct cpu *cpu = this_cpu();
    struct task *prev;
    struct task *next;

    if (in_irq_context())
        panic("sched_schedule: called from IRQ context");
    if (cpu->current == NULL || cpu->idle_task == NULL)
        panic("sched_schedule: scheduler not initialized");
    if (cpu->current->preempt_count != 0U)
        panic("sched_schedule: task %u has preempt_count=%u",
              cpu->current->id, cpu->current->preempt_count);

    spin_lock(&cpu->rq_lock);
    atomic_store_release_u32(&cpu->need_resched, 0U);

    prev = cpu->current;
    if (!prev->on_cpu)
        panic("sched_schedule: current task %u is not on_cpu", prev->id);
    if (prev->cpu_affinity != cpu->cpu_index)
        panic("sched_schedule: current task %u affinity %u, cpu %u", prev->id,
              prev->cpu_affinity, cpu->cpu_index);
    if (prev->on_rq)
        panic("sched_schedule: current task %u is on a run queue", prev->id);

    if (prev->state == TASK_STATE_RUNNING) {
        if (prev->wake_pending)
            panic("sched_schedule: RUNNING task %u has wake_pending",
                  prev->id);
        if (prev != cpu->idle_task) {
            prev->state = TASK_STATE_READY;
            sched_class_enqueue_locked(cpu, prev);
        }
    } else if (prev->state == TASK_STATE_BLOCKED) {
        if (prev->wake_pending) {
            prev->wake_pending = false;
            prev->state = TASK_STATE_READY;
            sched_class_enqueue_locked(cpu, prev);
        }
    } else {
        panic("sched_schedule: current task %u in state %u", prev->id,
              (uint32_t)prev->state);
    }

    next = sched_pick_next_locked(cpu);
    if (next == prev) {
        next->state = TASK_STATE_RUNNING;
        spin_unlock(&cpu->rq_lock);
        arch_irq_restore(flags);
        return;
    }

    if (next->state != TASK_STATE_READY)
        panic("sched_schedule: next task %u is not READY", next->id);
    if (next->on_rq)
        panic("sched_schedule: next task %u is still queued", next->id);
    if (next->sp == 0U)
        panic("sched_schedule: next task %u has no saved SP", next->id);
    if (next->on_cpu || next->wake_pending)
        panic("sched_schedule: next task %u is still on_cpu/pending",
              next->id);

    if (prev == cpu->idle_task)
        prev->state = TASK_STATE_READY;

    prev->on_cpu = false;
    next->state = TASK_STATE_RUNNING;
    next->on_cpu = true;
    next->wake_pending = false;
    spin_unlock(&cpu->rq_lock);
    /*
     * spin_unlock() calls preempt_enable() for the old current task, so the
     * current pointer must still be `prev` until the lock is released.
     * Newly selected tasks are already RUNNING/on_cpu, so remote wakers will
     * not try to modify them during this tiny window.
     */
    cpu->current = next;
    task_switch_raw(prev, next);
    arch_irq_restore(flags);
}
