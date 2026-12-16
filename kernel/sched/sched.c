#include "sched.h"
#include "sched_internal.h"

#include "atomic.h"
#include "hrtimer.h"
#include "kernel_cpu.h"
#include "kernel_port.h"
#include "latency.h"
#include "panic.h"
#include "sched_class.h"
#include "spinlock.h"
#include "task.h"
#include "time.h"
#include "types.h"

/* 阶段 8 的调度类优先级：RT > fair > idle。 */
static const struct sched_class *const sched_classes[] = {
    &sched_class_rt,
    &sched_class_fair,
    &sched_class_idle,
};

void sched_class_enqueue_locked(struct cpu *cpu, struct task *task)
{
    if (cpu == NULL || task == NULL)
        panic("sched_class_enqueue: null cpu/task");
    if (task->sched.class == NULL)
        panic("sched_class_enqueue: task %u has no class", task->id);
    if (task->cpu.affinity != cpu->cpu_index)
        panic("sched_class_enqueue: task %u affinity %u, cpu %u", task->id, task->cpu.affinity, cpu->cpu_index);
    if (task == cpu->idle_task)
        panic("sched_class_enqueue: idle task");
    if (task->sched.on_rq)
        panic("sched_class_enqueue: task %u is already on a run queue", task->id);
    if (task->state != TASK_STATE_READY)
        panic("sched_class_enqueue: task %u is not READY", task->id);

    task->sched.class->enqueue(cpu, task);
    if (!task->sched.on_rq)
        panic("sched_class_enqueue: class '%s' did not queue task %u", task->sched.class->name, task->id);
}

void sched_class_dequeue_locked(struct cpu *cpu, struct task *task)
{
    if (cpu == NULL || task == NULL)
        panic("sched_class_dequeue: null cpu/task");
    if (task->sched.class == NULL)
        panic("sched_class_dequeue: task %u has no class", task->id);
    if (!task->sched.on_rq)
        panic("sched_class_dequeue: task %u is not queued", task->id);

    task->sched.class->dequeue(cpu, task);
    if (task->sched.on_rq)
        panic("sched_class_dequeue: class '%s' did not dequeue task %u", task->sched.class->name, task->id);
}

void sched_lock_cpu_pair(struct cpu *a, struct cpu *b, struct sched_cpu_pair_lock *lock)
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

    lock->flags = port_irq_save();
    spin_lock(&lock->first->rq_lock);
    if (lock->second != NULL)
        spin_lock(&lock->second->rq_lock);
}

void sched_unlock_cpu_pair(struct sched_cpu_pair_lock *lock)
{
    if (lock->second != NULL)
        spin_unlock(&lock->second->rq_lock);
    spin_unlock(&lock->first->rq_lock);
    port_irq_restore(lock->flags);
}

/*
 * 锁定 @task 所属的运行队列。亲和性变更会获取源 CPU（以及目标 CPU）的
 * rq_lock，因此未持有 PI 锁的调用方必须在取得该锁后重新校验亲和性。
 * 该辅助函数会重试，直到它锁定的 CPU 仍是任务记录的 CPU。成功时中断
 * 保持关闭；*flags 保存恢复所需的状态。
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

        *flags = port_irq_save();
        spin_lock(&cpu->rq_lock);
        if (task->cpu.affinity == index)
            return cpu;
        spin_unlock(&cpu->rq_lock);
        port_irq_restore(*flags);
    }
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

void sched_kick_cpu(struct cpu *cpu)
{
    if (cpu == port_this_cpu())
        return;
    if (!cpu->online)
        return;
    port_send_resched_ipi(cpu->cpu_index);
}

/* 让本地 CPU 在当前临界区结束后接受一次重调度 trap。 */
static void sched_kick_self(void)
{
    struct cpu *cpu = port_this_cpu();

    if (port_in_irq_context() || !cpu->online || cpu->idle_task == NULL)
        return;
    port_send_resched_ipi(cpu->cpu_index);
}

/*
 * 本 CPU 上的 READY 任务会抢占当前正在运行的任务吗？
 * 这里采用 RT 唤醒规则：有效 RT 任务会立即打断 fair 任务或被提升的任务，
 * 更高 RT 优先级会抢占更低 RT 优先级。fair 任务的唤醒仍须等待 tick 或
 * trap 返回的调度点。
 */
static bool sched_ready_preempts_current_locked(struct cpu *cpu, struct task *task)
{
    struct task *cur = cpu->current;

    if (task == NULL || task->state != TASK_STATE_READY || !task->sched.on_rq)
        return false;
    if (cur == NULL || cur == cpu->idle_task)
        return true;
    if (!task_sched_is_rt(task))
        return false;

    /*
     * sched_schedule() 会在 rq_lock 下清除 on_cpu/switching_out 状态，
     * 然后在释放锁之后才发布 cpu->current = next。并发发生的 PI 提升可能
     * 在这个窗口内仍将即将切出的任务视为 current。这里保守地把这个过期的
     * current 当作可被 RT 任务抢占；如果此处漏发 IPI，刚刚被提升的持有者
     * 可能排在一个优先级更低的 next 任务之后而饿死。
     */
    if (!cur->cpu.on_cpu || cur->cpu.switching_out)
        return true;
    if (!task_sched_is_rt(cur))
        return true;
    return task_effective_rt_prio(task) > task_effective_rt_prio(cur);
}

static void sched_detach_sleep_locked(struct cpu *cpu, struct task *task)
{
    if (!task->wait.timed)
        return;
    if (!list_contains(&cpu->sleepq, &task->links.sleep))
        panic("sched: task %u timeout not in cpu %u sleepq", task->id, cpu->cpu_index);

    list_delete(&cpu->sleepq, &task->links.sleep);
    task->wait.timed = false;
    task->wait.deadline_ticks = 0U;
}

void sched_init(struct task *idle_task)
{
    struct cpu *cpu = port_this_cpu();

    if (port_irq_enabled())
        panic("sched_init: interrupts must be disabled");
    if (idle_task == NULL)
        panic("sched_init: null idle task");
    if (cpu->current != NULL || cpu->idle_task != NULL)
        panic("sched_init: scheduler already initialized on cpu %u", cpu->cpu_index);
    if (idle_task->state != TASK_STATE_RUNNING)
        panic("sched_init: idle task %u is not RUNNING", idle_task->id);
    if (idle_task->cpu.affinity != cpu->cpu_index)
        panic("sched_init: idle task affinity %u != cpu %u", idle_task->cpu.affinity, cpu->cpu_index);
    if (idle_task->sched.class != &sched_class_idle)
        panic("sched_init: idle task %u is not in the idle class", idle_task->id);

    if (cpu->finish_task != NULL || cpu->next_task != NULL)
        panic("sched_init: stale switch state on cpu %u", cpu->cpu_index);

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
    cpu->next_task = NULL;
    idle_task->cpu.on_cpu = true;
    idle_task->sched.on_rq = false;
    idle_task->cpu.wake_pending = false;
}

struct task *sched_current(void)
{
    /* 读取 port_this_cpu() 与 current 之间不能留下被抢占并迁移的窗口。 */
    uint64_t flags = port_irq_save();
    struct task *cur = port_this_cpu()->current;

    port_irq_restore(flags);
    return cur;
}

void sched_finish_switch(void)
{
    struct cpu *cpu = port_this_cpu();
    struct task *prev = cpu->finish_task;
    uint64_t flags;
    bool dead;

    if (prev == NULL)
        return;

    flags = port_irq_save();
    spin_lock(&cpu->rq_lock);
    if (cpu->finish_task != prev || !prev->cpu.switching_out || prev->cpu.affinity != cpu->cpu_index)
        panic("sched_finish_switch: corrupt switch state on cpu %u", cpu->cpu_index);
    dead = prev->state == TASK_STATE_DEAD;
    prev->cpu.switching_out = false;
    cpu->finish_task = NULL;
    cpu->next_task = NULL;
    spin_unlock(&cpu->rq_lock);

    /*
     * DEAD 任务的栈/槽位只能在此签收之后复用。此时 next 任务已经在执行，
     * 因此发布 exit.done 并唤醒 join 等待者。这里不持有其他锁：rq_lock 已在
     * 上面释放，而 join 等待队列锁是外层的条件锁（锁序为 condition -> rq）。
     */
    if (dead)
        task_exit_ready(prev);
    port_irq_restore(flags);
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
        panic("sched_enqueue: task %u invalid affinity %u", task->id, task->cpu.affinity);
    if (task->cpu.on_cpu)
        panic("sched_enqueue: task %u is still on_cpu", task->id);
    if (task->state != TASK_STATE_READY)
        panic("sched_enqueue: task %u is not READY", task->id);
    if (task->sched.on_rq)
        panic("sched_enqueue: task %u is already queued", task->id);

    /*
     * 处于 READY 但尚未入队的任务，可能被并发的 task_set_affinity()/
     * sched_set_pi_boost() 重新配置（例如任务刚创建、其指针已被共享）。
     * 在最终校验期间同时持有该任务记录的源 rq 和选定的目标 rq；如果源
     * CPU/亲和性或 pin/RT 策略发生变化，则重试。
     */
    for (;;) {
        source_cpu = task->cpu.affinity;
        if (source_cpu >= CONFIG_SMP_CPUS)
            panic("sched_enqueue: task %u invalid affinity %u", task->id, source_cpu);
        source = &cpus[source_cpu];
        if (source->idle_task == NULL)
            panic("sched_enqueue: source cpu %u scheduler not initialized", source_cpu);
        if (!source->online)
            panic("sched_enqueue: source cpu %u is offline", source_cpu);

        target_cpu = task->cpu.pinned ? source_cpu : sched_choose_cpu_unpinned();
        if (task_sched_is_rt(task))
            target_cpu = task->cpu.affinity;
        if (target_cpu >= CONFIG_SMP_CPUS)
            panic("sched_enqueue: invalid target cpu %u", target_cpu);
        target = &cpus[target_cpu];
        if (target->idle_task == NULL)
            panic("sched_enqueue: cpu %u scheduler not initialized", target->cpu_index);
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

        if ((task->cpu.pinned || task_sched_is_rt(task)) && task->cpu.affinity != target_cpu) {
            sched_unlock_cpu_pair(&pair);
            continue;
        }
        if (task == target->current)
            panic("sched_enqueue: cannot queue current task %u", task->id);

        task->cpu.affinity = target_cpu;
        sched_class_enqueue_locked(target, task);
        atomic_store_release_u32(&target->need_resched, 1U);
        kick = target != port_this_cpu();
        local_preempt = !kick && sched_ready_preempts_current_locked(target, task);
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
    bool newly_woken = true;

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
        if (task->cpu.wake_pending)
            newly_woken = false;
        task->cpu.wake_pending = true;
    } else {
        task->cpu.wake_pending = false;
        task->state = TASK_STATE_READY;
        latency_mark_wake(task);
        sched_class_enqueue_locked(cpu, task);
    }
    atomic_store_release_u32(&cpu->need_resched, 1U);
    return newly_woken;
}

bool sched_unblock(struct task *task)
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
        panic("sched_unblock: task %u invalid affinity %u", task->id, task->cpu.affinity);

    /*
     * 调用方已经从等待结构中移除了该等待者。如果在选择唤醒目标期间，
     * 并发的 task_set_affinity() 改变了它的 CPU，我们必须重试而不能返回：
     * 之后等待队列无法重建这次待处理的唤醒。
     */
    for (;;) {
        source_cpu = task->cpu.affinity;
        if (source_cpu >= CONFIG_SMP_CPUS)
            panic("sched_unblock: task %u invalid affinity %u", task->id, source_cpu);
        source = &cpus[source_cpu];
        if (source->idle_task == NULL)
            panic("sched_unblock: cpu %u scheduler not initialized", source->cpu_index);
        if (!source->online)
            panic("sched_unblock: cpu %u is offline", source->cpu_index);

        target_cpu = source_cpu;
        if (!task->cpu.pinned && !task_sched_is_rt(task) && task->state == TASK_STATE_BLOCKED && !task->cpu.on_cpu &&
            !task->cpu.switching_out && task->timing.hrtimer_deadline_ns == 0U)
            target_cpu = sched_choose_cpu_unpinned();
        if (target_cpu >= CONFIG_SMP_CPUS)
            panic("sched_unblock: invalid target cpu %u", target_cpu);
        target = &cpus[target_cpu];
        if (target->idle_task == NULL)
            panic("sched_unblock: cpu %u scheduler not initialized", target->cpu_index);
        if (!target->online)
            panic("sched_unblock: cpu %u is offline", target->cpu_index);

        sched_lock_cpu_pair(source, target, &pair);
        if (task->cpu.affinity != source_cpu) {
            bool still_blocked = task->state == TASK_STATE_BLOCKED;

            sched_unlock_cpu_pair(&pair);
            if (still_blocked)
                continue;
            return false;
        }
        if (task->state != TASK_STATE_BLOCKED) {
            sched_unlock_cpu_pair(&pair);
            return false;
        }
        break;
    }

    if (task->cpu.on_cpu || task->cpu.pinned || task_sched_is_rt(task) || task->cpu.switching_out ||
        task->timing.hrtimer_deadline_ns != 0U || target == source) {
        woke = sched_wake_locked(source, task);
        if (woke)
            target_cpu = source->cpu_index;
    } else {
        /*
         * 未 pinned 且已离开 CPU 的任务正在被唤醒，因此可以直接丢弃它的
         * 超时设置，而不必换算基准。它下次将运行在选定的 CPU 上。
         */
        sched_detach_sleep_locked(source, task);
        task->cpu.affinity = target_cpu;
        woke = sched_wake_locked(target, task);
        if (!woke)
            panic("sched_unblock: target wake failed for task %u", task->id);
    }

    if (woke) {
        if (target_cpu != port_this_cpu()->cpu_index) {
            kick = true;
        } else {
            local_preempt = sched_ready_preempts_current_locked(&cpus[target_cpu], task);
        }
    }

    sched_unlock_cpu_pair(&pair);
    if (kick)
        sched_kick_cpu(&cpus[target_cpu]);
    else if (local_preempt)
        sched_kick_self();
    return woke;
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
            panic("sched_set_pi_boost: task %u invalid cpu %u", task->id, cpu_index);
        panic("sched_set_pi_boost: cpu %u is not ready", cpu_index);
    }

    old_class = task->sched.class;
    old_rt = task_sched_is_rt(task);
    old_prio = task_effective_rt_prio(task);

    new_rt = task->sched.policy != TASK_SCHED_NORMAL || priority != 0U;
    new_prio = task_effective_rt_prio_with_pi(task, priority);
    new_class = new_rt ? &sched_class_rt : &sched_class_fair;
    lowered = old_rt && (!new_rt || new_prio < old_prio);
    changed = old_class != new_class || (new_rt && old_prio != new_prio);
    requeue = changed && task->state == TASK_STATE_READY && task->sched.on_rq && !task->cpu.on_cpu;

    /*
     * 先出队再修改 pi.priority，这样旧优先级队列仍然可确定；随后更新
     * 调度类/优先级并重新入队。
     */
    if (requeue)
        sched_class_dequeue_locked(cpu, task);
    task->pi.priority = priority;
    task->sched.class = new_class;
    if (task->sched.policy == TASK_SCHED_RR && task->pi.priority <= task->sched.rt_priority &&
        task->sched.rt_slice == 0U)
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
    port_irq_restore(flags);

    if (local_kick) {
        if (cpu == port_this_cpu())
            sched_kick_self();
        else
            sched_kick_cpu(cpu);
    }
}

void sched_request_resched(void)
{
    struct cpu *cpu = port_this_cpu();

    atomic_store_release_u32(&cpu->need_resched, 1U);
}

bool sched_need_resched(void)
{
    struct cpu *cpu = port_this_cpu();

    return atomic_load_acquire_u32(&cpu->need_resched) != 0U;
}

/*
 * timer tick 记账。运行于 timer IRQ 上下文，且从不调度；当当前调度类
 * 需要进行重调度判断时返回 true（fair 记账、RR 时间片耗尽或 idle）。
 * sched_tick_event() 会根据返回值请求重调度。
 */
bool sched_tick(void)
{
    struct cpu *cpu = port_this_cpu();
    struct task *cur;
    uint64_t flags;
    bool need = false;

    if (cpu->idle_task == NULL)
        return false;

    flags = port_irq_save();
    spin_lock(&cpu->rq_lock);
    cur = cpu->current;
    if (cur != NULL && cur->state == TASK_STATE_RUNNING && cur->sched.class != NULL && cur->sched.class->tick != NULL)
        need = cur->sched.class->tick(cpu, cur);
    spin_unlock(&cpu->rq_lock);
    port_irq_restore(flags);
    return need;
}

void sched_tick_event(void)
{
    struct cpu *cpu = port_this_cpu();

    atomic_fetch_add_u32(&cpu->timer_ticks, 1U);
    task_sleep_tick();
    if (sched_tick())
        sched_request_resched();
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

    if (task->state == TASK_STATE_DEAD || task->state == TASK_STATE_NEW || task->sched.class != &sched_class_fair) {
        spin_unlock(&target->rq_lock);
        port_irq_restore(flags);
        return false;
    }

    task->sched.weight = weight;
    spin_unlock(&target->rq_lock);
    port_irq_restore(flags);
    return true;
}

void sched_yield(void)
{
    uint64_t flags = port_irq_save();
    struct cpu *cpu = port_this_cpu();

    if (cpu->current != NULL)
        cpu->current->sched.yield_requested = true;
    sched_schedule();
    port_irq_restore(flags);
}

void sched_schedule(void)
{
    uint64_t flags = port_irq_save();
    struct cpu *cpu = port_this_cpu();
    struct task *prev;
    struct task *next;

    if (port_in_irq_context())
        panic("sched_schedule: called from IRQ context");
    if (cpu->current == NULL || cpu->idle_task == NULL)
        panic("sched_schedule: scheduler not initialized");
    if (cpu->current->preempt_count != 0U)
        panic("sched_schedule: task %u has preempt_count=%u", cpu->current->id, cpu->current->preempt_count);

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
        panic("sched_schedule: current task %u affinity %u, cpu %u", prev->id, prev->cpu.affinity, cpu->cpu_index);
    if (prev->sched.on_rq)
        panic("sched_schedule: current task %u is on a run queue", prev->id);

    if (prev->state == TASK_STATE_RUNNING) {
        bool yield = prev->sched.yield_requested;

        if (prev->cpu.wake_pending)
            panic("sched_schedule: RUNNING task %u has wake_pending", prev->id);
        prev->sched.yield_requested = false;
        prev->sched.rt_requeue_head = false;
        if (prev != cpu->idle_task) {
            if (prev->sched.class == &sched_class_rt) {
                bool tail = yield;

                if (task_rt_is_rr_effective(prev) && prev->sched.rt_slice == 0U)
                    tail = true;
                prev->sched.rt_requeue_head = !tail;
            } else if (yield && prev->sched.class == &sched_class_fair) {
                /*
                 * fair_enqueue 需要区分普通重新入队和显式 yield：后者必须
                 * 排到当前其他可运行 fair 任务之后，否则低 vruntime 会让
                 * sched_yield() 立即重新选中自己。
                 */
                prev->sched.yield_requested = true;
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
         * task_exit() 绝不能让已死亡的任务重新变为可运行。它的栈和槽位
         * 会一直保留，直到下一个任务在 sched_finish_switch() 中发布
         * exit.done。
         */
        prev->sched.yield_requested = false;
        prev->sched.rt_requeue_head = false;
    } else {
        panic("sched_schedule: current task %u in state %u", prev->id, (uint32_t)prev->state);
    }

    next = sched_pick_next_locked(cpu);
    if (next == prev) {
        if (prev->state == TASK_STATE_DEAD)
            panic("sched_schedule: DEAD task %u selected again", prev->id);
        next->state = TASK_STATE_RUNNING;
        spin_unlock(&cpu->rq_lock);
        port_irq_restore(flags);
        return;
    }

    if (next->state != TASK_STATE_READY)
        panic("sched_schedule: next task %u is not READY", next->id);
    if (next->sched.on_rq)
        panic("sched_schedule: next task %u is still queued", next->id);
    if (next->sp == 0U)
        panic("sched_schedule: next task %u has no saved SP", next->id);
    if (next->cpu.on_cpu || next->cpu.wake_pending)
        panic("sched_schedule: next task %u is still on_cpu/pending", next->id);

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
    /*
     * 在释放 rq_lock 之前登记 next。current 仍必须是 prev（spin_unlock 的
     * preempt_enable 要递减 prev 的计数），但负载扫描需要看到这个已经出队、
     * 即将运行的 fair 任务；否则切换窗口里整颗 CPU 会短暂显示为空载。
     */
    cpu->next_task = next;
    spin_unlock(&cpu->rq_lock);
    /*
     * spin_unlock() 会为旧的 current 任务调用 preempt_enable()，因此释放锁
     * 之前 current 指针必须仍然是 `prev`。新选中的任务已经处于
     * RUNNING/on_cpu，所以远端唤醒者在这个极短窗口内不会尝试修改它们。
     * 但另一个 READY 任务的 PI 提升仍可能观察到这个过期指针；抢占辅助
     * 函数会保守地处理正在切出的 current。
     */
    cpu->current = next;
    task_switch_raw(prev, next);
    sched_finish_switch();
    port_irq_restore(flags);
}
