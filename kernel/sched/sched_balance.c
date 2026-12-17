#include "kt/sched.h"
#include "kt/host.h"

#include "kt/atomic.h"
#include "kt/kernel_cpu.h"
#include "kt/kernel_port.h"
#include "kt/list.h"
#include "kt/rt_mutex.h"
#include "kt/sched_class.h"
#include "sched_internal.h"
#include "kt/spinlock.h"
#include "kt/task.h"
#include "kt/timer.h"
#include "kt/types.h"

/*
 * CPU 放置、亲和性迁移与 idle 负载均衡。
 *
 * 调度状态机（入队/唤醒/切换）仍在 sched.c；本文件负责决定任务落在哪个
 * CPU、显式的 kt_task_set_affinity() 改绑，以及 idle CPU 拉取 unpinned fair
 * 任务。双 CPU 操作通过 sched_internal.h 提供的 kt_sched_lock_cpu_pair() 按
 * CPU 编号升序加锁。
 */

/*
 * 仅凭最初的无锁检查无法推断的亲和性规则。调用时必须持有任务源 CPU 的
 * rq_lock（迁移时则要同时持有两个 CPU 的锁）。pi.waiting 是 blocked_on
 * 的 release/acquire 镜像，使调度器代码在持有 rq_lock 时无需获取 PI 锁，
 * 也能校验 rt_mutex 等待者。
 */
static bool sched_affinity_guard_blocked_locked(const struct kt_task *task)
{
    if (task->state == KT_TASK_STATE_DEAD || task->state == KT_TASK_STATE_NEW)
        return true;
    if (kt_task_sched_is_rt(task))
        return true;
    return kt_atomic_load_acquire_u32(&task->pi.waiting) != 0U;
}

/*
 * 用于未 pinned 的 fair 任务放置的负载指标。正在运行/已重新入队的 fair
 * current、调度器已选出但尚未发布为 current 的 next_task，以及 fair runq
 * 中的任务都计入；即使 fair 队列为空，运行 fair 任务的 CPU 也不算 idle。
 *
 * current 在切换窗口中可能已重新进入 runq，next_task 则已从 runq 取出；
 * 按指针去重后统计，避免整颗 CPU 在切换窗口短暂显示为空载或重复计数。
 * 较小的静态任务上限使扫描成本对本阶段而言足够低。
 */
static void sched_fair_load_locked(struct kt_cpu *cpu, uint32_t *nr, uint64_t *weight_sum)
{
    kt_list_node_t *node;
    uint32_t count = 0U;
    uint64_t sum = 0U;
    struct kt_task *current = cpu->current;
    struct kt_task *next = cpu->next_task;

    if (current != NULL && current->sched.class == &kt_sched_class_fair &&
        (current->state == KT_TASK_STATE_RUNNING || current->sched.on_rq)) {
        count++;
        sum += current->sched.weight;
    }
    if (next != NULL && next != current && next->sched.class == &kt_sched_class_fair) {
        count++;
        sum += next->sched.weight;
    }

    for (node = kt_list_first(&cpu->runq); node != NULL; node = kt_list_node_next(node)) {
        struct kt_task *task = kt_list_node_parent(node, struct kt_task, links.run);

        if (task == current || task == next)
            continue;
        if (task->sched.class == &kt_sched_class_fair) {
            count++;
            sum += task->sched.weight;
        }
    }

    *nr = count;
    *weight_sum = sum;
}

/* 从类队列中选择 vruntime 最高、未 pinned 的 READY fair 任务。 */
static struct kt_task *sched_find_unpinned_victim_locked(struct kt_cpu *cpu)
{
    kt_list_node_t *node = kt_list_last(&cpu->runq);

    while (node != NULL) {
        struct kt_task *task = kt_list_node_parent(node, struct kt_task, links.run);

        if (task->sched.class == &kt_sched_class_fair && task->state == KT_TASK_STATE_READY && task->sched.on_rq &&
            !task->cpu.pinned && !task->cpu.switching_out && task->timing.hrtimer_deadline_ns == 0U)
            return task;
        node = kt_list_node_pre(node);
    }
    return NULL;
}

/*
 * 为新任务或刚被唤醒的未 pinned 任务选择负载最低的在线 CPU。负载由
 * （权重和，nr_running）衡量；并列时选择较小 CPU 索引以保证确定性。
 */
uint32_t kt_sched_choose_cpu_unpinned(void)
{
    struct kt_cpu *self = kt_port_this_cpu();
    uint32_t best = self->cpu_index;
    uint64_t best_weight = 0U;
    uint32_t best_nr = 0U;
    bool found = false;

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        struct kt_cpu *cpu = &kt_cpus[i];
        uint32_t nr;
        uint64_t weight_sum;
        uint64_t flags;

        if (!cpu->online || cpu->idle_task == NULL)
            continue;
        flags = kt_port_irq_save();
        kt_spin_lock(&cpu->rq_lock);
        sched_fair_load_locked(cpu, &nr, &weight_sum);
        kt_spin_unlock(&cpu->rq_lock);
        kt_port_irq_restore(flags);

        if (!found || weight_sum < best_weight || (weight_sum == best_weight && nr < best_nr)) {
            best = i;
            best_weight = weight_sum;
            best_nr = nr;
            found = true;
        }
    }

    if (!found)
        kt_host_panic("sched_choose_cpu_unpinned: no online CPU");
    return best;
}

/* 任一调度类的本地运行队列中是否有 READY 任务？ */
static bool sched_local_has_work_locked(struct kt_cpu *cpu)
{
    if (!kt_list_is_empty(&cpu->runq))
        return true;
    for (uint32_t w = 0U; w < KT_ARRAY_SIZE(cpu->rt_bitmap); w++) {
        if (cpu->rt_bitmap[w] != 0U)
            return true;
    }
    return false;
}

/* 唤醒 idle CPU，使其 idle-pull 路径可以检查刚取消 pin 的任务。 */
static void sched_kick_idle_cpus(void)
{
    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        struct kt_cpu *cpu = &kt_cpus[i];
        bool idle;
        uint64_t flags;

        if (cpu == kt_port_this_cpu() || !cpu->online || cpu->idle_task == NULL)
            continue;

        flags = kt_port_irq_save();
        kt_spin_lock(&cpu->rq_lock);
        idle = cpu->current == cpu->idle_task;
        kt_spin_unlock(&cpu->rq_lock);
        kt_port_irq_restore(flags);

        if (idle)
            kt_sched_kick_cpu(cpu);
    }
}

bool kt_sched_balance_idle(void)
{
    struct kt_cpu *local = kt_port_this_cpu();
    struct kt_cpu *source;
    struct sched_cpu_pair_lock pair;
    uint32_t source_cpu = 0U;
    uint32_t best_nr = 0U;
    uint64_t best_weight = 0U;
    uint32_t nr;
    uint64_t weight_sum;
    struct kt_task *victim;
    bool found = false;
    uint64_t flags;
    bool has_work;

    if (local->idle_task == NULL || local->current != local->idle_task)
        return false;

    flags = kt_port_irq_save();
    kt_spin_lock(&local->rq_lock);
    has_work = sched_local_has_work_locked(local);
    kt_spin_unlock(&local->rq_lock);
    kt_port_irq_restore(flags);
    if (has_work)
        return true;

    for (uint32_t i = 0U; i < KT_CONFIG_SMP_CPUS; i++) {
        struct kt_cpu *candidate = &kt_cpus[i];

        if (candidate == local || !candidate->online || candidate->idle_task == NULL)
            continue;

        flags = kt_port_irq_save();
        kt_spin_lock(&candidate->rq_lock);
        sched_fair_load_locked(candidate, &nr, &weight_sum);
        victim = sched_find_unpinned_victim_locked(candidate);
        kt_spin_unlock(&candidate->rq_lock);
        kt_port_irq_restore(flags);

        if (victim == NULL || nr < 2U)
            continue;
        if (!found || weight_sum > best_weight || (weight_sum == best_weight && nr > best_nr)) {
            source_cpu = i;
            best_weight = weight_sum;
            best_nr = nr;
            found = true;
        }
    }

    if (!found) {
        flags = kt_port_irq_save();
        kt_spin_lock(&local->rq_lock);
        has_work = sched_local_has_work_locked(local);
        kt_spin_unlock(&local->rq_lock);
        kt_port_irq_restore(flags);
        return has_work;
    }

    source = &kt_cpus[source_cpu];
    kt_sched_lock_cpu_pair(source, local, &pair);

    if (local->current != local->idle_task) {
        kt_sched_unlock_cpu_pair(&pair);
        return false;
    }
    if (sched_local_has_work_locked(local)) {
        kt_sched_unlock_cpu_pair(&pair);
        return true;
    }

    sched_fair_load_locked(source, &nr, &weight_sum);
    victim = sched_find_unpinned_victim_locked(source);
    if (victim == NULL || nr < 2U) {
        kt_sched_unlock_cpu_pair(&pair);
        return false;
    }

    if (victim->cpu.on_cpu || victim->cpu.switching_out || victim->state != KT_TASK_STATE_READY ||
        victim->cpu.affinity != source->cpu_index)
        kt_host_panic("sched_balance_idle: invalid victim %u state=%u on_cpu=%u sw=%u", victim->id, (uint32_t)victim->state,
              victim->cpu.on_cpu ? 1U : 0U, victim->cpu.switching_out ? 1U : 0U);
    kt_sched_class_dequeue_locked(source, victim);
    victim->cpu.affinity = local->cpu_index;
    kt_sched_class_enqueue_locked(local, victim);
    kt_atomic_store_release_u32(&local->need_resched, 1U);
    kt_sched_unlock_cpu_pair(&pair);
    return true;
}

bool kt_task_set_affinity(struct kt_task *task, uint32_t cpu)
{
    struct kt_cpu *source;
    struct kt_cpu *target;
    struct sched_cpu_pair_lock pair;
    uint32_t old_cpu;
    uint64_t flags;
    bool kick = false;
    bool kick_idle = false;
    bool ok = false;
    bool unpin = cpu == KT_CPU_AFFINITY_ANY;

    if (task == NULL)
        kt_host_panic("task_set_affinity: null task");
    if (!unpin && cpu >= KT_CONFIG_SMP_CPUS)
        return false;
    old_cpu = task->cpu.affinity;
    if (old_cpu >= KT_CONFIG_SMP_CPUS)
        return false;

    source = &kt_cpus[old_cpu];
    if (source->idle_task == NULL || !source->online)
        return false;
    if (task == source->idle_task || task->sched.class == &kt_sched_class_idle)
        return false;
    if (task->state == KT_TASK_STATE_DEAD || task->state == KT_TASK_STATE_NEW)
        return false;
    if (kt_task_sched_is_rt(task) || kt_rt_mutex_task_is_waiting(task))
        return false; /* 不做 RT 迁移，也不迁移 rt_mutex 等待者 */

    if (unpin) {
        flags = kt_port_irq_save();
        kt_spin_lock(&source->rq_lock);
        if (task->cpu.affinity != old_cpu || sched_affinity_guard_blocked_locked(task)) {
            kt_spin_unlock(&source->rq_lock);
            kt_port_irq_restore(flags);
            return false;
        }
        task->cpu.pinned = false;
        kick_idle = task->state == KT_TASK_STATE_READY && task->sched.on_rq;
        kt_spin_unlock(&source->rq_lock);
        kt_port_irq_restore(flags);
        if (kick_idle)
            sched_kick_idle_cpus();
        return true;
    }

    target = &kt_cpus[cpu];
    if (target->idle_task == NULL || !target->online)
        return false;

    if (old_cpu == cpu) {
        flags = kt_port_irq_save();
        kt_spin_lock(&source->rq_lock);
        if (task->cpu.affinity != old_cpu || sched_affinity_guard_blocked_locked(task)) {
            kt_spin_unlock(&source->rq_lock);
            kt_port_irq_restore(flags);
            return false;
        }
        task->cpu.pinned = true;
        kt_spin_unlock(&source->rq_lock);
        kt_port_irq_restore(flags);
        return true;
    }

    kt_sched_lock_cpu_pair(source, target, &pair);

    if (task->cpu.affinity != old_cpu || sched_affinity_guard_blocked_locked(task))
        goto out;
    if (task->cpu.on_cpu || task->state == KT_TASK_STATE_RUNNING || task->cpu.switching_out ||
        task->timing.hrtimer_deadline_ns != 0U)
        goto out;

    if (task->state == KT_TASK_STATE_READY) {
        if (task->sched.on_rq) {
            kt_sched_class_dequeue_locked(source, task);
            task->cpu.affinity = cpu;
            task->cpu.pinned = true;
            kt_sched_class_enqueue_locked(target, task);
            kt_atomic_store_release_u32(&target->need_resched, 1U);
            kick = true;
        } else {
            task->cpu.affinity = cpu;
            task->cpu.pinned = true;
        }
        ok = true;
    } else if (task->state == KT_TASK_STATE_BLOCKED) {
        if (task->wait.timed) {
            uint32_t source_now;
            uint32_t target_now;
            uint32_t remaining = 0U;

            if (!kt_list_contains(&source->sleepq, &task->links.sleep))
                kt_host_panic("task_set_affinity: task %u timeout not in source sleepq", task->id);
            if (kt_list_contains(&target->sleepq, &task->links.sleep))
                kt_host_panic("task_set_affinity: task %u already in target sleepq", task->id);

            /*
             * timer_ticks 是每 CPU 的，且各 CPU 的起点并不同步。将绝对
             * deadline 换算到目标 CPU 的 tick 域，以保留剩余的墙钟时间。
             */
            source_now = kt_timer_ticks_of(source->cpu_index);
            if (!kt_timer_tick_reached(source_now, task->wait.deadline_ticks))
                remaining = task->wait.deadline_ticks - source_now;
            target_now = kt_timer_ticks_of(target->cpu_index);

            kt_list_delete(&source->sleepq, &task->links.sleep);
            kt_list_insert_last(&target->sleepq, &task->links.sleep);
            task->wait.deadline_ticks = target_now + remaining;
        }
        task->cpu.affinity = cpu;
        task->cpu.pinned = true;
        ok = true;
    }

out:
    kt_sched_unlock_cpu_pair(&pair);
    if (kick)
        kt_sched_kick_cpu(target);
    return ok;
}
