#include "sched.h"

#include "atomic.h"
#include "cpu.h"
#include "lapic.h"
#include "panic.h"
#include "spinlock.h"
#include "task.h"
#include "trap.h"
#include "types.h"

static void sched_rq_push_locked(struct cpu *cpu, struct task *task)
{
    if (task == NULL)
        panic("sched_rq_push: null task");
    if (task == cpu->idle_task)
        panic("sched_rq_push: idle task");
    if (task->cpu_affinity != cpu->cpu_index)
        panic("sched_rq_push: task %u affinity %u, cpu %u", task->id,
              task->cpu_affinity, cpu->cpu_index);
    if (task->state != TASK_STATE_READY)
        panic("sched_rq_push: task %u is not READY", task->id);
    if (list_contains(&cpu->runq, &task->run_node))
        panic("sched_rq_push: task %u is already queued", task->id);

    list_insert_last(&cpu->runq, &task->run_node);
}

static struct task *sched_rq_pop_locked(struct cpu *cpu)
{
    list_node_t *node;
    struct task *task;

    node = list_delete_first(&cpu->runq);
    if (node == NULL)
        return NULL;

    task = list_node_parent(node, struct task, run_node);
    if (task->state != TASK_STATE_READY)
        panic("sched_rq_pop: head task %u is not READY", task->id);
    if (task->cpu_affinity != cpu->cpu_index)
        panic("sched_rq_pop: task %u affinity mismatch", task->id);
    return task;
}

static struct task *sched_pick_next_locked(struct cpu *cpu)
{
    struct task *task = sched_rq_pop_locked(cpu);

    return task != NULL ? task : cpu->idle_task;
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

    spinlock_init(&cpu->rq_lock);
    list_init(&cpu->runq);
    list_init(&cpu->sleepq);
    cpu->current = idle_task;
    cpu->idle_task = idle_task;
    idle_task->on_cpu = true;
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
    if (list_contains(&target->runq, &task->run_node))
        panic("sched_enqueue: task %u is already queued", task->id);

    sched_rq_push_locked(target, task);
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
        sched_rq_push_locked(cpu, task);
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
    if (list_contains(&cpu->runq, &prev->run_node))
        panic("sched_schedule: current task %u is on the run queue", prev->id);

    if (prev->state == TASK_STATE_RUNNING) {
        if (prev->wake_pending)
            panic("sched_schedule: RUNNING task %u has wake_pending",
                  prev->id);
        if (prev != cpu->idle_task) {
            prev->state = TASK_STATE_READY;
            sched_rq_push_locked(cpu, prev);
        }
    } else if (prev->state == TASK_STATE_BLOCKED) {
        if (prev->wake_pending) {
            prev->wake_pending = false;
            prev->state = TASK_STATE_READY;
            sched_rq_push_locked(cpu, prev);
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
