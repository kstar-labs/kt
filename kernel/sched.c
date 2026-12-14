#include "sched.h"

#include "atomic.h"
#include "cpu.h"
#include "hrtimer.h"
#include "lapic.h"
#include "latency.h"
#include "panic.h"
#include "rt_mutex.h"
#include "sched_class.h"
#include "spinlock.h"
#include "task.h"
#include "time.h"
#include "timer.h"
#include "trap.h"
#include "types.h"

/* Phase 8 class priority: RT > fair > idle. */
static const struct sched_class *const sched_classes[] = {
    &sched_class_rt,
    &sched_class_fair,
    &sched_class_idle,
};

static void sched_class_enqueue_locked(struct cpu *cpu, struct task *task)
{
    if (cpu == NULL || task == NULL)
        panic("sched_class_enqueue: null cpu/task");
    if (task->sched.class == NULL)
        panic("sched_class_enqueue: task %u has no class", task->id);
    if (task->cpu.affinity != cpu->cpu_index)
        panic("sched_class_enqueue: task %u affinity %u, cpu %u", task->id,
              task->cpu.affinity, cpu->cpu_index);
    if (task == cpu->idle_task)
        panic("sched_class_enqueue: idle task");
    if (task->sched.on_rq)
        panic("sched_class_enqueue: task %u is already on a run queue",
              task->id);
    if (task->state != TASK_STATE_READY)
        panic("sched_class_enqueue: task %u is not READY", task->id);

    task->sched.class->enqueue(cpu, task);
    if (!task->sched.on_rq)
        panic("sched_class_enqueue: class '%s' did not queue task %u",
              task->sched.class->name, task->id);
}

static void sched_class_dequeue_locked(struct cpu *cpu, struct task *task)
{
    if (cpu == NULL || task == NULL)
        panic("sched_class_dequeue: null cpu/task");
    if (task->sched.class == NULL)
        panic("sched_class_dequeue: task %u has no class", task->id);
    if (!task->sched.on_rq)
        panic("sched_class_dequeue: task %u is not queued", task->id);

    task->sched.class->dequeue(cpu, task);
    if (task->sched.on_rq)
        panic("sched_class_dequeue: class '%s' did not dequeue task %u",
              task->sched.class->name, task->id);
}

struct sched_cpu_pair_lock {
    struct cpu *first;
    struct cpu *second;
    uint64_t flags;
};

static void sched_lock_cpu_pair(struct cpu *a, struct cpu *b,
                                struct sched_cpu_pair_lock *lock)
{
    if (a == NULL || b == NULL)
        panic("sched_lock_cpu_pair: null cpu");

    if (a == b) {
        lock->first = a;
        lock->second = NULL;
    } else if (a->cpu_index < b->cpu_index) {
        lock->first = a;
        lock->second = b;
    } else {
        lock->first = b;
        lock->second = a;
    }

    lock->flags = arch_irq_save();
    spin_lock(&lock->first->rq_lock);
    if (lock->second != NULL)
        spin_lock(&lock->second->rq_lock);
}

static void sched_unlock_cpu_pair(struct sched_cpu_pair_lock *lock)
{
    if (lock->second != NULL)
        spin_unlock(&lock->second->rq_lock);
    spin_unlock(&lock->first->rq_lock);
    arch_irq_restore(lock->flags);
}

/*
 * Lock the run queue owning @task.  Affinity changes take the source (and
 * target) rq_lock, so a caller that is not holding the PI lock must validate
 * the affinity again after taking the lock.  This helper retries until the
 * CPU it locked is still the task's recorded CPU.  Interrupts are left
 * disabled on success; *flags owns the restore state.
 */
static struct cpu *sched_lock_task_cpu(struct task *task, uint64_t *flags)
{
    for (;;) {
        uint32_t index = task->cpu.affinity;
        struct cpu *cpu;

        if (index >= CONFIG_SMP_CPUS)
            return NULL;
        cpu = &cpus[index];
        if (cpu->idle_task == NULL || !cpu->online)
            return NULL;

        *flags = arch_irq_save();
        spin_lock(&cpu->rq_lock);
        if (task->cpu.affinity == index)
            return cpu;
        spin_unlock(&cpu->rq_lock);
        arch_irq_restore(*flags);
    }
}

/*
 * Affinity rules that cannot be inferred from the initial unlocked checks
 * alone.  Must be called with the task's source rq_lock held (or both CPUs'
 * locks for a move).  pi.waiting is the release/acquire mirror of blocked_on
 * so scheduler code can validate rt_mutex waiters without taking the PI lock
 * while holding rq_lock.
 */
static bool sched_affinity_guard_blocked_locked(const struct task *task)
{
    if (task->state == TASK_STATE_DEAD || task->state == TASK_STATE_NEW)
        return true;
    if (task_sched_is_rt(task))
        return true;
    return atomic_load_acquire_u32(&task->pi.waiting) != 0U;
}

/*
 * Load metrics for unpinned fair-task placement.  Both the currently running
 * fair task and queued fair tasks count; a CPU running a fair task is not
 * idle even when its fair queue is empty.  The small static task limit makes
 * a scan cheap enough for this phase.
 */
static void sched_fair_load_locked(struct cpu *cpu, uint32_t *nr,
                                   uint64_t *weight_sum)
{
    list_node_t *node;
    uint32_t count = 0U;
    uint64_t sum = 0U;
    struct task *current;

    for (node = list_first(&cpu->runq); node != NULL;
         node = list_node_next(node)) {
        struct task *task = list_node_parent(node, struct task, links.run);

        if (task->sched.class == &sched_class_fair) {
            count++;
            sum += task->sched.weight;
        }
    }

    current = cpu->current;
    if (current != NULL && current->sched.class == &sched_class_fair) {
        count++;
        sum += current->sched.weight;
    }

    *nr = count;
    *weight_sum = sum;
}

/* Select the highest-vruntime unpinned READY fair task in a class queue. */
static struct task *sched_find_unpinned_victim_locked(struct cpu *cpu)
{
    list_node_t *node = list_last(&cpu->runq);

    while (node != NULL) {
        struct task *task = list_node_parent(node, struct task, links.run);

        if (task->sched.class == &sched_class_fair &&
            task->state == TASK_STATE_READY && task->sched.on_rq &&
            !task->cpu.pinned && !task->cpu.switching_out &&
            task->timing.hrtimer_deadline_ns == 0U)
            return task;
        node = list_node_pre(node);
    }
    return NULL;
}

/*
 * Choose the least-loaded online CPU for a new/woken unpinned task.  Load is
 * (weight sum, nr_running); ties keep the lower CPU index for determinism.
 */
static uint32_t sched_choose_cpu_unpinned(void)
{
    struct cpu *self = this_cpu();
    uint32_t best = self->cpu_index;
    uint64_t best_weight = 0U;
    uint32_t best_nr = 0U;
    bool found = false;

    for (uint32_t i = 0U; i < CONFIG_SMP_CPUS; i++) {
        struct cpu *cpu = &cpus[i];
        uint32_t nr;
        uint64_t weight_sum;
        uint64_t flags;

        if (!cpu->online || cpu->idle_task == NULL)
            continue;
        flags = arch_irq_save();
        spin_lock(&cpu->rq_lock);
        sched_fair_load_locked(cpu, &nr, &weight_sum);
        spin_unlock(&cpu->rq_lock);
        arch_irq_restore(flags);

        if (!found || weight_sum < best_weight ||
            (weight_sum == best_weight && nr < best_nr)) {
            best = i;
            best_weight = weight_sum;
            best_nr = nr;
            found = true;
        }
    }

    if (!found)
        panic("sched_choose_cpu_unpinned: no online CPU");
    return best;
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

/* Ask the local CPU to take a reschedule trap after its current critical section. */
static void sched_kick_self(void)
{
    struct cpu *cpu = this_cpu();

    if (in_irq_context() || !cpu->online || cpu->idle_task == NULL)
        return;
    lapic_send_ipi(cpu->apic_id, (uint8_t)TRAP_VECTOR_RESCHED);
}

/*
 * Would a READY task of this CPU preempt the currently running task?
 * This is the RT wakeup rule: an effective RT task interrupts fair/boosted
 * work immediately, and a higher RT priority interrupts a lower RT priority.
 * Fair wakes still wait for a tick/trap-return scheduling point.
 */
static bool sched_ready_preempts_current_locked(struct cpu *cpu,
                                                struct task *task)
{
    struct task *cur = cpu->current;

    if (task == NULL || task->state != TASK_STATE_READY || !task->sched.on_rq)
        return false;
    if (cur == NULL || cur == cpu->idle_task)
        return true;
    if (!task_sched_is_rt(task))
        return false;

    /*
     * sched_schedule() clears on_cpu/switching_out under rq_lock before it
     * publishes cpu->current = next after releasing the lock.  A concurrent
     * PI boost can observe the outgoing task as current in that window.
     * Treat that stale current conservatively as preemptible by an RT task;
     * missing the kick here could starve a newly boosted owner behind a
     * lower-priority next task.
     */
    if (!cur->cpu.on_cpu || cur->cpu.switching_out)
        return true;
    if (!task_sched_is_rt(cur))
        return true;
    return task_effective_rt_prio(task) > task_effective_rt_prio(cur);
}

/* Any class's local run queue has a READY task? */
static bool sched_local_has_work_locked(struct cpu *cpu)
{
    if (!list_is_empty(&cpu->runq))
        return true;
    for (uint32_t w = 0U; w < ARRAY_SIZE(cpu->rt_bitmap); w++) {
        if (cpu->rt_bitmap[w] != 0U)
            return true;
    }
    return false;
}

/* Wake idle CPUs so their idle-pull path can inspect newly unpinned work. */
static void sched_kick_idle_cpus(void)
{
    for (uint32_t i = 0U; i < CONFIG_SMP_CPUS; i++) {
        struct cpu *cpu = &cpus[i];
        bool idle;
        uint64_t flags;

        if (cpu == this_cpu() || !cpu->online || cpu->idle_task == NULL)
            continue;

        flags = arch_irq_save();
        spin_lock(&cpu->rq_lock);
        idle = cpu->current == cpu->idle_task;
        spin_unlock(&cpu->rq_lock);
        arch_irq_restore(flags);

        if (idle)
            sched_kick_cpu(cpu);
    }
}

static void sched_detach_sleep_locked(struct cpu *cpu, struct task *task)
{
    if (!task->wait.timed)
        return;
    if (!list_contains(&cpu->sleepq, &task->links.sleep))
        panic("sched: task %u timeout not in cpu %u sleepq", task->id,
              cpu->cpu_index);

    list_delete(&cpu->sleepq, &task->links.sleep);
    task->wait.timed = false;
    task->wait.deadline_ticks = 0U;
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
    if (idle_task->cpu.affinity != cpu->cpu_index)
        panic("sched_init: idle task affinity %u != cpu %u",
              idle_task->cpu.affinity, cpu->cpu_index);
    if (idle_task->sched.class != &sched_class_idle)
        panic("sched_init: idle task %u is not in the idle class",
              idle_task->id);

    if (cpu->finish_task != NULL)
        panic("sched_init: stale switch finish task on cpu %u",
              cpu->cpu_index);

    spinlock_init(&cpu->rq_lock);
    list_init(&cpu->runq);
    for (uint32_t p = 0U; p < SCHED_RT_PRIO_LEVELS; p++)
        list_init(&cpu->rt_queue[p]);
    for (uint32_t w = 0U; w < ARRAY_SIZE(cpu->rt_bitmap); w++)
        cpu->rt_bitmap[w] = 0U;
    list_init(&cpu->sleepq);
    list_init(&cpu->hrtimerq);
    cpu->current = idle_task;
    cpu->idle_task = idle_task;
    cpu->finish_task = NULL;
    idle_task->cpu.on_cpu = true;
    idle_task->sched.on_rq = false;
    idle_task->cpu.wake_pending = false;
}

struct task *sched_current(void)
{
    return this_cpu()->current;
}

void sched_finish_switch(void)
{
    struct cpu *cpu = this_cpu();
    struct task *prev = cpu->finish_task;
    uint64_t flags;
    bool dead;

    if (prev == NULL)
        return;

    flags = arch_irq_save();
    spin_lock(&cpu->rq_lock);
    if (cpu->finish_task != prev || !prev->cpu.switching_out ||
        prev->cpu.affinity != cpu->cpu_index)
        panic("sched_finish_switch: corrupt switch state on cpu %u",
              cpu->cpu_index);
    dead = prev->state == TASK_STATE_DEAD;
    prev->cpu.switching_out = false;
    cpu->finish_task = NULL;
    spin_unlock(&cpu->rq_lock);

    /*
     * A DEAD task's stack/slot may only be reused after this sign-off.  The
     * next task is now executing, so publish exit.done and wake joiners.
     * No other lock is held here: rq_lock was released above and the join
     * wait-queue lock is the outer condition lock (condition -> rq order).
     */
    if (dead)
        task_exit_ready(prev);
    arch_irq_restore(flags);
}

void sched_enqueue(struct task *task)
{
    struct cpu *source;
    struct cpu *target;
    struct sched_cpu_pair_lock pair;
    uint32_t source_cpu;
    uint32_t target_cpu;
    bool kick = false;
    bool local_preempt = false;

    if (task == NULL)
        panic("sched_enqueue: null task");
    if (task->cpu.affinity >= CONFIG_SMP_CPUS)
        panic("sched_enqueue: task %u invalid affinity %u", task->id,
              task->cpu.affinity);
    if (task->cpu.on_cpu)
        panic("sched_enqueue: task %u is still on_cpu", task->id);
    if (task->state != TASK_STATE_READY)
        panic("sched_enqueue: task %u is not READY", task->id);
    if (task->sched.on_rq)
        panic("sched_enqueue: task %u is already queued", task->id);

    /*
     * A READY-not-queued task can be reconfigured concurrently by
     * task_set_affinity()/sched_set_pi_boost() (for example when a task was
     * just created and its pointer is shared).  Hold both the task's
     * recorded source rq and the selected target rq across the final
     * validation, then retry if the source/affinity or pin/RT policy moved.
     */
    for (;;) {
        source_cpu = task->cpu.affinity;
        if (source_cpu >= CONFIG_SMP_CPUS)
            panic("sched_enqueue: task %u invalid affinity %u", task->id,
                  source_cpu);
        source = &cpus[source_cpu];
        if (source->idle_task == NULL)
            panic("sched_enqueue: source cpu %u scheduler not initialized",
                  source_cpu);
        if (!source->online)
            panic("sched_enqueue: source cpu %u is offline", source_cpu);

        target_cpu = task->cpu.pinned
                         ? source_cpu
                         : sched_choose_cpu_unpinned();
        if (task_sched_is_rt(task))
            target_cpu = task->cpu.affinity;
        if (target_cpu >= CONFIG_SMP_CPUS)
            panic("sched_enqueue: invalid target cpu %u", target_cpu);
        target = &cpus[target_cpu];
        if (target->idle_task == NULL)
            panic("sched_enqueue: cpu %u scheduler not initialized",
                  target->cpu_index);
        if (!target->online)
            panic("sched_enqueue: cpu %u is offline", target->cpu_index);

        sched_lock_cpu_pair(source, target, &pair);

        if (task->cpu.affinity != source_cpu) {
            sched_unlock_cpu_pair(&pair);
            continue;
        }
        if (task->cpu.on_cpu)
            panic("sched_enqueue: task %u is still on_cpu", task->id);
        if (task->state != TASK_STATE_READY)
            panic("sched_enqueue: task %u is not READY", task->id);
        if (task->sched.on_rq)
            panic("sched_enqueue: task %u is already queued", task->id);

        if ((task->cpu.pinned || task_sched_is_rt(task)) &&
            task->cpu.affinity != target_cpu) {
            sched_unlock_cpu_pair(&pair);
            continue;
        }
        if (task == target->current)
            panic("sched_enqueue: cannot queue current task %u", task->id);

        task->cpu.affinity = target_cpu;
        sched_class_enqueue_locked(target, task);
        atomic_store_release_u32(&target->need_resched, 1U);
        kick = target != this_cpu();
        local_preempt = !kick &&
            sched_ready_preempts_current_locked(target, task);
        sched_unlock_cpu_pair(&pair);

        if (kick)
            sched_kick_cpu(target);
        else if (local_preempt)
            sched_kick_self();
        return;
    }
}

bool sched_wake_locked(struct cpu *cpu, struct task *task)
{
    if (cpu == NULL || task == NULL)
        panic("sched_wake_locked: null cpu/task");
    if (task->cpu.affinity != cpu->cpu_index)
        panic("sched_wake_locked: task %u affinity mismatch", task->id);
    if (task->state != TASK_STATE_BLOCKED)
        return false;

    sched_detach_sleep_locked(cpu, task);
    hrtimer_cancel_locked(cpu, task);

    if (task->cpu.on_cpu) {
        if (task != cpu->current)
            panic("sched_wake_locked: on_cpu task %u is not current", task->id);
        task->cpu.wake_pending = true;
    } else {
        task->cpu.wake_pending = false;
        task->state = TASK_STATE_READY;
        latency_mark_wake(task);
        sched_class_enqueue_locked(cpu, task);
    }
    atomic_store_release_u32(&cpu->need_resched, 1U);
    return true;
}

void sched_unblock(struct task *task)
{
    struct cpu *source;
    struct cpu *target;
    struct sched_cpu_pair_lock pair;
    uint32_t source_cpu;
    uint32_t target_cpu;
    bool woke = false;
    bool kick = false;
    bool local_preempt = false;

    if (task == NULL)
        panic("sched_unblock: null task");
    if (task->cpu.affinity >= CONFIG_SMP_CPUS)
        panic("sched_unblock: task %u invalid affinity %u", task->id,
              task->cpu.affinity);

    /*
     * The waiter has already been removed from its wait structure by the
     * caller.  If a concurrent task_set_affinity() changes its CPU while we
     * are selecting a wake target, we must retry rather than return: the
     * pending wake cannot be reconstructed by the wait queue afterwards.
     */
    for (;;) {
        source_cpu = task->cpu.affinity;
        if (source_cpu >= CONFIG_SMP_CPUS)
            panic("sched_unblock: task %u invalid affinity %u", task->id,
                  source_cpu);
        source = &cpus[source_cpu];
        if (source->idle_task == NULL)
            panic("sched_unblock: cpu %u scheduler not initialized",
                  source->cpu_index);
        if (!source->online)
            panic("sched_unblock: cpu %u is offline", source->cpu_index);

        target_cpu = source_cpu;
        if (!task->cpu.pinned && !task_sched_is_rt(task) &&
            task->state == TASK_STATE_BLOCKED &&
            !task->cpu.on_cpu && !task->cpu.switching_out &&
            task->timing.hrtimer_deadline_ns == 0U)
            target_cpu = sched_choose_cpu_unpinned();
        if (target_cpu >= CONFIG_SMP_CPUS)
            panic("sched_unblock: invalid target cpu %u", target_cpu);
        target = &cpus[target_cpu];
        if (target->idle_task == NULL)
            panic("sched_unblock: cpu %u scheduler not initialized",
                  target->cpu_index);
        if (!target->online)
            panic("sched_unblock: cpu %u is offline", target->cpu_index);

        sched_lock_cpu_pair(source, target, &pair);
        if (task->cpu.affinity != source_cpu) {
            bool still_blocked = task->state == TASK_STATE_BLOCKED;

            sched_unlock_cpu_pair(&pair);
            if (still_blocked)
                continue;
            return;
        }
        if (task->state != TASK_STATE_BLOCKED) {
            sched_unlock_cpu_pair(&pair);
            return;
        }
        break;
    }

    if (task->cpu.on_cpu || task->cpu.pinned || task_sched_is_rt(task) ||
        task->cpu.switching_out || task->timing.hrtimer_deadline_ns != 0U ||
        target == source) {
        woke = sched_wake_locked(source, task);
        if (woke)
            target_cpu = source->cpu_index;
    } else {
        /*
         * An unpinned off-CPU task is being woken now, so its timeout can be
         * dropped rather than rebased.  Its next run is on the selected CPU.
         */
        sched_detach_sleep_locked(source, task);
        task->cpu.affinity = target_cpu;
        woke = sched_wake_locked(target, task);
        if (!woke)
            panic("sched_unblock: target wake failed for task %u", task->id);
    }

    if (woke) {
        if (target_cpu != this_cpu()->cpu_index) {
            kick = true;
        } else {
            local_preempt = sched_ready_preempts_current_locked(
                &cpus[target_cpu], task);
        }
    }

    sched_unlock_cpu_pair(&pair);
    if (kick)
        sched_kick_cpu(&cpus[target_cpu]);
    else if (local_preempt)
        sched_kick_self();
}

void sched_set_pi_boost(struct task *task, uint8_t priority)
{
    struct cpu *cpu;
    const struct sched_class *old_class;
    const struct sched_class *new_class;
    uint64_t flags;
    bool old_rt;
    bool new_rt;
    bool lowered;
    bool changed;
    bool requeue;
    bool local_kick = false;
    uint8_t old_prio;
    uint8_t new_prio;

    if (task == NULL)
        panic("sched_set_pi_boost: null task");
    if (priority > SCHED_RT_PRIO_MAX)
        panic("sched_set_pi_boost: invalid priority %u", priority);
    if (task->sched.class == &sched_class_idle)
        panic("sched_set_pi_boost: idle task %u", task->id);
    if (task->pi.priority == priority)
        return;

    cpu = sched_lock_task_cpu(task, &flags);
    if (cpu == NULL) {
        uint32_t cpu_index = task->cpu.affinity;

        if (cpu_index >= CONFIG_SMP_CPUS)
            panic("sched_set_pi_boost: task %u invalid cpu %u", task->id,
                  cpu_index);
        panic("sched_set_pi_boost: cpu %u is not ready", cpu_index);
    }

    old_class = task->sched.class;
    old_rt = task_sched_is_rt(task);
    old_prio = task_effective_rt_prio(task);

    new_rt = task->sched.policy != TASK_SCHED_NORMAL || priority != 0U;
    new_prio = task_effective_rt_prio_with_pi(task, priority);
    new_class = new_rt ? &sched_class_rt : &sched_class_fair;
    lowered = old_rt && (!new_rt || new_prio < old_prio);
    changed = old_class != new_class ||
              (new_rt && old_prio != new_prio);
    requeue = changed && task->state == TASK_STATE_READY &&
              task->sched.on_rq && !task->cpu.on_cpu;

    /*
     * Dequeue before changing pi.priority so the old priority queue is
     * still known; then update the class/priority and re-enqueue.
     */
    if (requeue)
        sched_class_dequeue_locked(cpu, task);
    task->pi.priority = priority;
    task->sched.class = new_class;
    if (task->sched.policy == TASK_SCHED_RR &&
        task->pi.priority <= task->sched.rt_priority && task->sched.rt_slice == 0U)
        task->sched.rt_slice = SCHED_RR_QUANTUM_TICKS;
    if (requeue) {
        task->sched.rt_requeue_head = false;
        sched_class_enqueue_locked(cpu, task);
    }

    if (changed) {
        if (task->state == TASK_STATE_READY)
            local_kick = sched_ready_preempts_current_locked(cpu, task);
        else if (task->state == TASK_STATE_RUNNING && lowered)
            local_kick = true;
    }
    if (local_kick)
        atomic_store_release_u32(&cpu->need_resched, 1U);

    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);

    if (local_kick) {
        if (cpu == this_cpu())
            sched_kick_self();
        else
            sched_kick_cpu(cpu);
    }
}

/*
 * Timer tick accounting.  Runs in timer IRQ context and never schedules;
 * it returns true when the current class wants a reschedule decision (fair
 * accounting, RR slice expiry, or idle).  The caller only raises
 * need_resched when this returns true or another event set it.
 */
bool sched_tick(void)
{
    struct cpu *cpu = this_cpu();
    struct task *cur;
    uint64_t flags;
    bool need = false;

    if (cpu->idle_task == NULL)
        return false;

    flags = arch_irq_save();
    spin_lock(&cpu->rq_lock);
    cur = cpu->current;
    if (cur != NULL && cur->state == TASK_STATE_RUNNING &&
        cur->sched.class != NULL && cur->sched.class->tick != NULL)
        need = cur->sched.class->tick(cpu, cur);
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);
    return need;
}

bool sched_balance_idle(void)
{
    struct cpu *local = this_cpu();
    struct cpu *source;
    struct sched_cpu_pair_lock pair;
    uint32_t source_cpu = 0U;
    uint32_t best_nr = 0U;
    uint64_t best_weight = 0U;
    uint32_t nr;
    uint64_t weight_sum;
    struct task *victim;
    bool found = false;
    uint64_t flags;
    bool has_work;

    if (local->idle_task == NULL || local->current != local->idle_task)
        return false;

    flags = arch_irq_save();
    spin_lock(&local->rq_lock);
    has_work = sched_local_has_work_locked(local);
    spin_unlock(&local->rq_lock);
    arch_irq_restore(flags);
    if (has_work)
        return true;

    for (uint32_t i = 0U; i < CONFIG_SMP_CPUS; i++) {
        struct cpu *candidate = &cpus[i];

        if (candidate == local || !candidate->online ||
            candidate->idle_task == NULL)
            continue;

        flags = arch_irq_save();
        spin_lock(&candidate->rq_lock);
        sched_fair_load_locked(candidate, &nr, &weight_sum);
        victim = sched_find_unpinned_victim_locked(candidate);
        spin_unlock(&candidate->rq_lock);
        arch_irq_restore(flags);

        if (victim == NULL || nr < 2U)
            continue;
        if (!found || weight_sum > best_weight ||
            (weight_sum == best_weight && nr > best_nr)) {
            source_cpu = i;
            best_weight = weight_sum;
            best_nr = nr;
            found = true;
        }
    }

    if (!found) {
        flags = arch_irq_save();
        spin_lock(&local->rq_lock);
        has_work = sched_local_has_work_locked(local);
        spin_unlock(&local->rq_lock);
        arch_irq_restore(flags);
        return has_work;
    }

    source = &cpus[source_cpu];
    sched_lock_cpu_pair(source, local, &pair);

    if (local->current != local->idle_task) {
        sched_unlock_cpu_pair(&pair);
        return false;
    }
    if (sched_local_has_work_locked(local)) {
        sched_unlock_cpu_pair(&pair);
        return true;
    }

    sched_fair_load_locked(source, &nr, &weight_sum);
    victim = sched_find_unpinned_victim_locked(source);
    if (victim == NULL || nr < 2U) {
        sched_unlock_cpu_pair(&pair);
        return false;
    }

    if (victim->cpu.on_cpu || victim->cpu.switching_out ||
        victim->state != TASK_STATE_READY ||
        victim->cpu.affinity != source->cpu_index)
        panic("sched_balance_idle: invalid victim %u state=%u on_cpu=%u sw=%u",
              victim->id, (uint32_t)victim->state,
              victim->cpu.on_cpu ? 1U : 0U, victim->cpu.switching_out ? 1U : 0U);
    sched_class_dequeue_locked(source, victim);
    victim->cpu.affinity = local->cpu_index;
    sched_class_enqueue_locked(local, victim);
    atomic_store_release_u32(&local->need_resched, 1U);
    sched_unlock_cpu_pair(&pair);
    return true;
}

bool task_set_weight(struct task *task, uint32_t weight)
{
    struct cpu *target;
    uint64_t flags;

    if (task == NULL)
        panic("task_set_weight: null task");
    if (weight < SCHED_WEIGHT_MIN || weight > SCHED_WEIGHT_MAX)
        panic("task_set_weight: invalid weight %u", weight);
    if (task->state == TASK_STATE_DEAD || task->state == TASK_STATE_NEW)
        return false;
    if (task->sched.class != &sched_class_fair)
        return false;

    target = sched_lock_task_cpu(task, &flags);
    if (target == NULL)
        return false;

    if (task->state == TASK_STATE_DEAD || task->state == TASK_STATE_NEW ||
        task->sched.class != &sched_class_fair) {
        spin_unlock(&target->rq_lock);
        arch_irq_restore(flags);
        return false;
    }

    task->sched.weight = weight;
    spin_unlock(&target->rq_lock);
    arch_irq_restore(flags);
    return true;
}

bool task_set_affinity(struct task *task, uint32_t cpu)
{
    struct cpu *source;
    struct cpu *target;
    struct sched_cpu_pair_lock pair;
    uint32_t old_cpu;
    uint64_t flags;
    bool kick = false;
    bool kick_idle = false;
    bool ok = false;
    bool unpin = cpu == CPU_AFFINITY_ANY;

    if (task == NULL)
        panic("task_set_affinity: null task");
    if (!unpin && cpu >= CONFIG_SMP_CPUS)
        return false;
    old_cpu = task->cpu.affinity;
    if (old_cpu >= CONFIG_SMP_CPUS)
        return false;

    source = &cpus[old_cpu];
    if (source->idle_task == NULL || !source->online)
        return false;
    if (task == source->idle_task || task->sched.class == &sched_class_idle)
        return false;
    if (task->state == TASK_STATE_DEAD || task->state == TASK_STATE_NEW)
        return false;
    if (task_sched_is_rt(task) || rt_mutex_task_is_waiting(task))
        return false; /* no RT migration or rt_mutex waiter migration */

    if (unpin) {
        flags = arch_irq_save();
        spin_lock(&source->rq_lock);
        if (task->cpu.affinity != old_cpu ||
            sched_affinity_guard_blocked_locked(task)) {
            spin_unlock(&source->rq_lock);
            arch_irq_restore(flags);
            return false;
        }
        task->cpu.pinned = false;
        kick_idle = task->state == TASK_STATE_READY && task->sched.on_rq;
        spin_unlock(&source->rq_lock);
        arch_irq_restore(flags);
        if (kick_idle)
            sched_kick_idle_cpus();
        return true;
    }

    target = &cpus[cpu];
    if (target->idle_task == NULL || !target->online)
        return false;

    if (old_cpu == cpu) {
        flags = arch_irq_save();
        spin_lock(&source->rq_lock);
        if (task->cpu.affinity != old_cpu ||
            sched_affinity_guard_blocked_locked(task)) {
            spin_unlock(&source->rq_lock);
            arch_irq_restore(flags);
            return false;
        }
        task->cpu.pinned = true;
        spin_unlock(&source->rq_lock);
        arch_irq_restore(flags);
        return true;
    }

    sched_lock_cpu_pair(source, target, &pair);

    if (task->cpu.affinity != old_cpu ||
        sched_affinity_guard_blocked_locked(task))
        goto out;
    if (task->cpu.on_cpu || task->state == TASK_STATE_RUNNING ||
        task->cpu.switching_out || task->timing.hrtimer_deadline_ns != 0U)
        goto out;

    if (task->state == TASK_STATE_READY) {
        if (task->sched.on_rq) {
            sched_class_dequeue_locked(source, task);
            task->cpu.affinity = cpu;
            task->cpu.pinned = true;
            sched_class_enqueue_locked(target, task);
            atomic_store_release_u32(&target->need_resched, 1U);
            kick = true;
        } else {
            task->cpu.affinity = cpu;
            task->cpu.pinned = true;
        }
        ok = true;
    } else if (task->state == TASK_STATE_BLOCKED) {
        if (task->wait.timed) {
            uint32_t source_now;
            uint32_t target_now;
            uint32_t remaining = 0U;

            if (!list_contains(&source->sleepq, &task->links.sleep))
                panic("task_set_affinity: task %u timeout not in source sleepq",
                      task->id);
            if (list_contains(&target->sleepq, &task->links.sleep))
                panic("task_set_affinity: task %u already in target sleepq",
                      task->id);

            /*
             * timer_ticks are per-CPU and their origins are not synchronized.
             * Preserve the remaining wall time by rebasing the absolute
             * deadline into the target CPU's tick domain.
             */
            source_now = atomic_load_acquire_u32(&source->timer_ticks);
            if (!timer_tick_reached(source_now, task->wait.deadline_ticks))
                remaining = task->wait.deadline_ticks - source_now;
            target_now = atomic_load_acquire_u32(&target->timer_ticks);

            list_delete(&source->sleepq, &task->links.sleep);
            list_insert_last(&target->sleepq, &task->links.sleep);
            task->wait.deadline_ticks = target_now + remaining;
        }
        task->cpu.affinity = cpu;
        task->cpu.pinned = true;
        ok = true;
    }

out:
    sched_unlock_cpu_pair(&pair);
    if (kick)
        sched_kick_cpu(target);
    return ok;
}

void sched_yield(void)
{
    uint64_t flags = arch_irq_save();
    struct cpu *cpu = this_cpu();

    if (cpu->current != NULL)
        cpu->current->sched.yield_requested = true;
    sched_schedule();
    arch_irq_restore(flags);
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
    if (cpu->finish_task != NULL)
        panic("sched_schedule: previous switch not finished");
    atomic_store_release_u32(&cpu->need_resched, 0U);

    prev = cpu->current;
    if (prev->cpu.switching_out)
        panic("sched_schedule: current task %u is switching out", prev->id);
    if (!prev->cpu.on_cpu)
        panic("sched_schedule: current task %u is not on_cpu", prev->id);
    if (prev->cpu.affinity != cpu->cpu_index)
        panic("sched_schedule: current task %u affinity %u, cpu %u", prev->id,
              prev->cpu.affinity, cpu->cpu_index);
    if (prev->sched.on_rq)
        panic("sched_schedule: current task %u is on a run queue", prev->id);

    if (prev->state == TASK_STATE_RUNNING) {
        bool yield = prev->sched.yield_requested;

        if (prev->cpu.wake_pending)
            panic("sched_schedule: RUNNING task %u has wake_pending",
                  prev->id);
        prev->sched.yield_requested = false;
        prev->sched.rt_requeue_head = false;
        if (prev != cpu->idle_task) {
            if (prev->sched.class == &sched_class_rt) {
                bool tail = yield;

                if (task_rt_is_rr_effective(prev) &&
                    prev->sched.rt_slice == 0U)
                    tail = true;
                prev->sched.rt_requeue_head = !tail;
            }
            prev->state = TASK_STATE_READY;
            sched_class_enqueue_locked(cpu, prev);
        }
    } else if (prev->state == TASK_STATE_BLOCKED) {
        prev->sched.yield_requested = false;
        prev->sched.rt_requeue_head = false;
        if (prev->cpu.wake_pending) {
            prev->cpu.wake_pending = false;
            prev->state = TASK_STATE_READY;
            sched_class_enqueue_locked(cpu, prev);
        }
    } else if (prev->state == TASK_STATE_DEAD) {
        /*
         * task_exit() must never make a dead task runnable again.  Its
         * stack and slot stay reserved until the next task's
         * sched_finish_switch() publishes exit.done.
         */
        prev->sched.yield_requested = false;
        prev->sched.rt_requeue_head = false;
    } else {
        panic("sched_schedule: current task %u in state %u", prev->id,
              (uint32_t)prev->state);
    }

    next = sched_pick_next_locked(cpu);
    if (next == prev) {
        if (prev->state == TASK_STATE_DEAD)
            panic("sched_schedule: DEAD task %u selected again", prev->id);
        next->state = TASK_STATE_RUNNING;
        spin_unlock(&cpu->rq_lock);
        arch_irq_restore(flags);
        return;
    }

    if (next->state != TASK_STATE_READY)
        panic("sched_schedule: next task %u is not READY", next->id);
    if (next->sched.on_rq)
        panic("sched_schedule: next task %u is still queued", next->id);
    if (next->sp == 0U)
        panic("sched_schedule: next task %u has no saved SP", next->id);
    if (next->cpu.on_cpu || next->cpu.wake_pending)
        panic("sched_schedule: next task %u is still on_cpu/pending",
              next->id);

    if (prev == cpu->idle_task)
        prev->state = TASK_STATE_READY;

    latency_mark_run(next, time_now_ns());
    latency_switch();

    prev->cpu.switching_out = true;
    cpu->finish_task = prev;
    prev->cpu.on_cpu = false;
    next->state = TASK_STATE_RUNNING;
    next->cpu.on_cpu = true;
    next->cpu.wake_pending = false;
    spin_unlock(&cpu->rq_lock);
    /*
     * spin_unlock() calls preempt_enable() for the old current task, so the
     * current pointer must still be `prev` until the lock is released.
     * Newly selected tasks are already RUNNING/on_cpu, so remote wakers will
     * not try to modify them during this tiny window.  A PI boost of another
     * READY task can still observe the stale pointer; the preemption helper
     * handles the switching-out current conservatively.
     */
    cpu->current = next;
    task_switch_raw(prev, next);
    sched_finish_switch();
    arch_irq_restore(flags);
}
