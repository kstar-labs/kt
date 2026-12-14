#include "task.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/switch.h"
#include "cpu.h"
#include "panic.h"
#include "sched.h"
#include "sched_class.h"
#include "spinlock.h"
#include "waitqueue.h"
#include "hrtimer.h"
#include "time.h"
#include "timer.h"
#include "trap.h"
#include "types.h"

#define TASK_STACK_SIZE 16384U
#define MAX_TASKS       16U
#define TASK_STACK_CANARY 0x5A5A5A5A5A5A5A5AULL

_Static_assert(offsetof(struct task, sp) == 0,
               "arch_context_switch stores prev->sp at offset 0");
_Static_assert((TASK_STACK_SIZE % 16U) == 0,
               "task stacks must be 16-byte aligned at the top");

extern uint8_t boot_stack_bottom[];
extern uint8_t boot_stack_top[];

struct task task_boot;

static struct task task_pool[MAX_TASKS];
static struct task ap_idle_tasks[MAX_CPUS];
static uint8_t task_stacks[MAX_TASKS][TASK_STACK_SIZE] ALIGNED(16);
static uint32_t next_task_id = 1U;
static spinlock_t task_pool_lock = SPINLOCK_INIT;
static wait_queue_t task_join_wq; /* initialized by task_init_boot() */

static void task_write_canary(struct task *task)
{
    *(volatile uint64_t *)(uintptr_t)task->stack_low = TASK_STACK_CANARY;
}

/*
 * Initialize the mutable fields shared by boot, AP-idle and pool tasks.
 * Stack bounds/sp, identity and class-specific policy are set by the caller
 * around this call; keeping the defaults here prevents a new field from
 * being initialized in only one of the three task types.
 */
static void task_init_state(struct task *task, const struct sched_class *class,
                            uint32_t cpu, bool pinned, bool on_cpu,
                            enum task_state state)
{
    task->state = state;
    task->preempt_count = 0U;

    task->cpu.affinity = cpu;
    task->cpu.pinned = pinned;
    task->cpu.on_cpu = on_cpu;
    task->cpu.wake_pending = false;
    task->cpu.switching_out = false;

    task->sched.class = class;
    task->sched.weight = SCHED_WEIGHT_DEFAULT;
    task->sched.vruntime = 0U;
    task->sched.runtime_ticks = 0U;
    task->sched.policy = TASK_SCHED_NORMAL;
    task->sched.rt_priority = 0U;
    task->sched.rt_slice = 0U;
    task->sched.on_rq = false;
    task->sched.yield_requested = false;
    task->sched.rt_requeue_head = false;

    task->pi.blocked_on = NULL;
    list_init(&task->pi.held_locks);
    task->pi.priority = 0U;
    task->pi.waiter_prio = 0U;
    task->pi.waiting = 0U;

    task->wait.queue = NULL;
    task->wait.deadline_ticks = 0U;
    task->wait.timed = false;

    task->timing.wake_ns = 0U;
    task->timing.hrtimer_deadline_ns = 0U;
    task->timing.timer_irq_latency_ns = 0U;

    list_node_init(&task->links.run);
    list_node_init(&task->links.sleep);
    list_node_init(&task->links.wait);
    list_node_init(&task->links.hrtimer);

    task->exit.status = 0;
    task->exit.done = false;
    task->exit.claimed = false;
}

void task_init_boot(void)
{
    /* No task can exit or join before the BSP boot initialization runs. */
    wait_queue_init(&task_join_wq);
    task_boot.sp = 0U;
    task_boot.stack_low = (uintptr_t)boot_stack_bottom;
    task_boot.stack_high = (uintptr_t)boot_stack_top;
    task_boot.entry = NULL;
    task_boot.arg = NULL;
    task_boot.id = 0U;
    task_boot.name = "boot";
    task_init_state(&task_boot, &sched_class_idle, 0U, true, true,
                    TASK_STATE_RUNNING);
    task_write_canary(&task_boot);
}

static struct task *task_create_common(bool pinned, uint32_t cpu,
                                       void (*entry)(void *), void *arg,
                                       const char *name)
{
    struct task *task = NULL;
    uint64_t flags;

    if (entry == NULL)
        panic("task_create: null entry");
    if (cpu >= CONFIG_SMP_CPUS || cpu >= MAX_CPUS)
        panic("task_create: invalid cpu %u", cpu);

    /*
     * The pool is singleton state shared by all CPUs.  Holding this lock
     * across slot selection and initialization also serializes creation
     * against task_join() reusing a dead slot.
     */
    spin_lock_irqsave(&task_pool_lock, &flags);
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        if (task_pool[i].state == TASK_STATE_NEW) {
            task = &task_pool[i];
            break;
        }
    }
    if (task == NULL) {
        spin_unlock_irqrestore(&task_pool_lock, flags);
        return NULL;
    }

    task->stack_low = (uintptr_t)&task_stacks[task - task_pool][0];
    task->stack_high = task->stack_low + TASK_STACK_SIZE;
    task->entry = entry;
    task->arg = arg;
    task->id = next_task_id++;
    task->name = name != NULL ? name : "task";
    task_init_state(task, &sched_class_fair, cpu, pinned, false,
                    TASK_STATE_NEW);

    task_write_canary(task);
    arch_task_init_context(task);
    task->state = TASK_STATE_READY;
    spin_unlock_irqrestore(&task_pool_lock, flags);
    return task;
}

struct task *task_create_on(uint32_t cpu, void (*entry)(void *), void *arg,
                            const char *name)
{
    return task_create_common(true, cpu, entry, arg, name);
}

struct task *task_create_unpinned(void (*entry)(void *), void *arg,
                                  const char *name)
{
    return task_create_common(false, this_cpu()->cpu_index, entry, arg, name);
}

struct task *task_create(void (*entry)(void *), void *arg, const char *name)
{
    return task_create_on(this_cpu()->cpu_index, entry, arg, name);
}

struct task *task_create_rt_on(uint32_t cpu, enum task_sched_policy policy,
                               uint8_t priority, void (*entry)(void *),
                               void *arg, const char *name)
{
    struct task *task;

    if (policy != TASK_SCHED_FIFO && policy != TASK_SCHED_RR)
        panic("task_create_rt_on: invalid policy %u", (uint32_t)policy);
    if (priority < SCHED_RT_PRIO_MIN || priority > SCHED_RT_PRIO_MAX)
        panic("task_create_rt_on: invalid priority %u", priority);

    task = task_create_common(true, cpu, entry, arg, name);
    if (task == NULL)
        return NULL;
    task->sched.policy = (uint8_t)policy;
    task->sched.rt_priority = priority;
    task->sched.rt_slice = 0U;
    task->sched.class = &sched_class_rt;
    return task;
}

struct task *task_create_rt(enum task_sched_policy policy, uint8_t priority,
                            void (*entry)(void *), void *arg,
                            const char *name)
{
    return task_create_rt_on(this_cpu()->cpu_index, policy, priority,
                             entry, arg, name);
}

struct task *task_init_ap_idle(uint32_t cpu, uintptr_t stack_low,
                               uintptr_t stack_high)
{
    struct task *task;

    if (cpu == 0U || cpu >= CONFIG_SMP_CPUS || cpu >= MAX_CPUS)
        panic("task_init_ap_idle: invalid cpu %u", cpu);
    if (stack_low == 0U || stack_high <= stack_low)
        panic("task_init_ap_idle: invalid stack bounds");

    task = &ap_idle_tasks[cpu];
    task->sp = 0U;
    task->stack_low = stack_low;
    task->stack_high = stack_high;
    task->entry = NULL;
    task->arg = NULL;
    task->id = 0x80000000U | cpu;
    task->name = "ap-idle";
    task_init_state(task, &sched_class_idle, cpu, true, true,
                    TASK_STATE_RUNNING);
    task_write_canary(task);
    return task;
}

/*
 * Called by the arch trampoline on a new task's first run.  The task is
 * already TASK_STATE_RUNNING (the switching path set it before switching
 * here).
 */
NORETURN void task_bootstrap(struct task *task)
{
    /* Complete the switch-out sign-off for the task we replaced. */
    sched_finish_switch();

    if (task == NULL || task->entry == NULL)
        panic("task_bootstrap: invalid task");

    if (task->state != TASK_STATE_RUNNING)
        panic("task_bootstrap: task %u is not RUNNING", task->id);

    /*
     * Phase 4: new kernel tasks start preemptible.  Stage 2/3 selftest
     * tasks that need the old IF=0 switch contract disable interrupts at
     * their entry immediately.
     */
    arch_irq_enable();
    task->entry(task->arg);
    task_exit(0);
}

void task_switch_raw(struct task *prev, struct task *next)
{
    if (prev == NULL || next == NULL)
        panic("task_switch_raw: null task");
    if (prev == next)
        panic("task_switch_raw: prev == next");
    if (arch_irq_enabled())
        panic("task_switch_raw: interrupts must be disabled");

    arch_context_switch(prev, next);
}

void task_switch(struct task *prev, struct task *next)
{
    if (prev == NULL || next == NULL)
        panic("task_switch: null task");
    if (prev == next)
        panic("task_switch: prev == next");
    if (arch_irq_enabled())
        panic("task_switch: interrupts must be disabled");
    if (prev->state != TASK_STATE_RUNNING)
        panic("task_switch: prev task %u is not RUNNING", prev->id);
    if (next->state != TASK_STATE_READY)
        panic("task_switch: next task %u is not READY", next->id);
    if (next->sp == 0U)
        panic("task_switch: next task %u has no saved SP", next->id);

    prev->state = TASK_STATE_READY;
    next->state = TASK_STATE_RUNNING;
    task_switch_raw(prev, next);
}

bool task_check_canary(const struct task *task)
{
    if (task == NULL || task->stack_low == 0U)
        return false;

    return *(const volatile uint64_t *)(uintptr_t)task->stack_low ==
           TASK_STACK_CANARY;
}

/* Shared context checks for APIs that may block/exit from a normal task. */
static struct task *task_current_running(const char *who)
{
    struct cpu *cpu = this_cpu();
    struct task *cur = cpu->current;

    if (who == NULL)
        who = "task operation";
    if (cur == NULL)
        panic("%s: no current task", who);
    if (in_irq_context())
        panic("%s: called from IRQ context", who);
    if (cur == cpu->idle_task)
        panic("%s: idle task cannot block or exit", who);
    if (cur->preempt_count != 0U)
        panic("%s: task %u has preempt_count=%u", who, cur->id,
              cur->preempt_count);
    if (cur->state != TASK_STATE_RUNNING)
        panic("%s: task %u is not RUNNING", who, cur->id);
    if (!arch_irq_enabled())
        panic("%s: interrupts disabled", who);
    return cur;
}

void task_assert_can_block(const char *who)
{
    (void)task_current_running(who != NULL ? who : "blocking call");
}

static bool task_is_pool_member(const struct task *task)
{
    uintptr_t base = (uintptr_t)&task_pool[0];
    uintptr_t addr;

    if (task == NULL)
        return false;
    addr = (uintptr_t)task;
    if (addr < base || addr >= base + sizeof(task_pool))
        return false;
    return ((addr - base) % sizeof(struct task)) == 0U;
}

/*
 * The join wait-queue condition.  exit.done is written by the update callback
 * below under the same wait-queue lock, so a waiter cannot miss the event.
 */
static bool task_exit_done(void *arg)
{
    struct task *task = arg;

    return task->exit.done;
}

static void task_exit_mark_done(void *arg)
{
    struct task *task = arg;

    task->exit.done = true;
}

void task_exit_ready(struct task *task)
{
    if (task == NULL || task->state != TASK_STATE_DEAD)
        return;

    /*
     * sched_finish_switch() has already cleared cpu.switching_out and
     * finish_task: the task is truly off its stack now.  Publish done and
     * wake any joiners while holding the wait-queue lock that guards the
     * condition.
     */
    wait_queue_signal_all(&task_join_wq, task_exit_mark_done, task);
}

/*
 * Return a fully reaped slot to the pool.  The caller holds task_pool_lock;
 * the target is DEAD and off CPU, so it owns no scheduler links any longer.
 * Identity and stack contents are deliberately cleared/left for the next
 * task_create(); the canary was checked by task_join().
 */
static void task_release_slot_locked(struct task *task)
{
    uint32_t old_cpu = task->cpu.affinity;

    task_init_state(task, &sched_class_fair, old_cpu, true, false,
                    TASK_STATE_NEW);
    task->sp = 0U;
    task->entry = NULL;
    task->arg = NULL;
    task->id = 0U;
    task->name = NULL;
}

NORETURN void task_exit(int status)
{
    struct cpu *cpu = this_cpu();
    struct task *cur;
    uint64_t flags;

    cur = task_current_running("task_exit");
    if (list_count(&cur->pi.held_locks) != 0)
        panic("task_exit: task %u still holds rt_mutex", cur->id);
    if (!task_check_canary(cur))
        panic("task_exit: task %u stack canary corrupted", cur->id);

    /*
     * Publish the zombie state under the local rq_lock, then switch away.
     * The next task calls sched_finish_switch() and only that sign-off
     * publishes exit.done, so no joiner can reclaim the stack before the
     * last register restore from it.  task_exit() never returns.
     */
    flags = arch_irq_save();
    spin_lock(&cpu->rq_lock);
    if (cur->state != TASK_STATE_RUNNING)
        panic("task_exit: task %u is not RUNNING", cur->id);
    cur->exit.status = status;
    cur->state = TASK_STATE_DEAD;
    spin_unlock(&cpu->rq_lock);
    sched_schedule();
    arch_irq_restore(flags);
    panic("task_exit: task %u returned after switch", cur->id);
}

bool task_join(struct task *target, int *status)
{
    struct task *cur;
    uint64_t flags;
    int exit_status;

    if (target == NULL)
        panic("task_join: null task");
    task_assert_can_block("task_join");
    cur = sched_current();
    if (target == cur)
        return false;
    if (!task_is_pool_member(target))
        return false;

    /*
     * Claim the target before blocking so a second joiner cannot race the
     * reap.  A free slot is invalid; a live task may be joined before it
     * exits.  The target is not reclaimed until exit.done is published.
     */
    spin_lock_irqsave(&task_pool_lock, &flags);
    if (target->state == TASK_STATE_NEW || target->exit.claimed) {
        spin_unlock_irqrestore(&task_pool_lock, flags);
        return false;
    }
    target->exit.claimed = true;
    spin_unlock_irqrestore(&task_pool_lock, flags);

    if (!wait_queue_wait(&task_join_wq, task_exit_done, target, 0U))
        panic("task_join: wait returned without exit for task %u", target->id);

    if (!task_check_canary(target))
        panic("task_join: task %u stack canary corrupted", target->id);

    spin_lock_irqsave(&task_pool_lock, &flags);
    if (target->state != TASK_STATE_DEAD || !target->exit.done ||
        target->cpu.on_cpu || target->cpu.switching_out) {
        panic("task_join: task %u not fully dead (state=%u done=%u on_cpu=%u sw=%u)",
              target->id, (uint32_t)target->state,
              target->exit.done ? 1U : 0U,
              target->cpu.on_cpu ? 1U : 0U,
              target->cpu.switching_out ? 1U : 0U);
    }
    exit_status = target->exit.status;
    task_release_slot_locked(target);
    spin_unlock_irqrestore(&task_pool_lock, flags);

    if (status != NULL)
        *status = exit_status;
    return true;
}

void task_prepare_block(list_t *wait_list, struct wait_queue *wq, bool timed,
                        uint32_t deadline)
{
    struct cpu *cpu = this_cpu();
    struct task *cur = cpu->current;

    if (wait_list == NULL)
        panic("task_prepare_block: null wait list");
    if (cur == NULL)
        panic("task_prepare_block: no current task");
    if (cur->cpu.affinity != cpu->cpu_index)
        panic("task_prepare_block: task %u affinity mismatch", cur->id);

    spin_lock(&cpu->rq_lock);
    if (cur->state != TASK_STATE_RUNNING)
        panic("task_prepare_block: task %u is not RUNNING", cur->id);
    if (list_contains(wait_list, &cur->links.wait))
        panic("task_prepare_block: task %u already on wait list", cur->id);
    if (list_contains(&cpu->sleepq, &cur->links.sleep))
        panic("task_prepare_block: task %u already on sleep queue", cur->id);

    cur->state = TASK_STATE_BLOCKED;
    cur->cpu.wake_pending = false;
    cur->wait.queue = wq;
    cur->wait.timed = timed;
    cur->wait.deadline_ticks = timed ? deadline : 0U;
    list_insert_last(wait_list, &cur->links.wait);
    if (timed)
        list_insert_last(&cpu->sleepq, &cur->links.sleep);
    spin_unlock(&cpu->rq_lock);
}

void task_block(void)
{
    struct cpu *cpu = this_cpu();
    struct task *cur = cpu->current;
    uint64_t flags;

    if (cur == NULL)
        panic("task_block: no current task");
    if (cur == cpu->idle_task)
        panic("task_block: idle task cannot block");
    if (in_irq_context())
        panic("task_block: called from IRQ context");
    if (cur->preempt_count != 0U)
        panic("task_block: task %u has preempt_count=%u", cur->id,
              cur->preempt_count);
    if (!arch_irq_enabled())
        panic("task_block: blocking with interrupts disabled");

    /*
     * A wakeup or a trap-return may already have scheduled this task away
     * and brought it back before it reaches this call; then it is RUNNING
     * and there is nothing left to sleep for.  A wake_pending recorded while
     * still on_cpu is resolved by sched_schedule() under the local rq_lock.
     */
    if (cur->state == TASK_STATE_RUNNING)
        return;
    if (cur->state != TASK_STATE_BLOCKED)
        panic("task_block: task %u is in state %u", cur->id,
              (uint32_t)cur->state);

    flags = arch_irq_save();
    if (cur->state == TASK_STATE_BLOCKED)
        sched_schedule();
    else if (cur->state != TASK_STATE_RUNNING)
        panic("task_block: task %u entered state %u", cur->id,
              (uint32_t)cur->state);
    arch_irq_restore(flags);
}

void task_unblock(struct task *task)
{
    if (task == NULL)
        panic("task_unblock: null task");
    sched_unblock(task);
}

void task_sleep_ticks(uint32_t ticks)
{
    struct cpu *cpu;
    struct task *cur;
    uint64_t flags;

    task_assert_can_block("task_sleep_ticks");
    if (ticks == 0U)
        return;

    cpu = this_cpu();
    cur = cpu->current;
    flags = arch_irq_save();
    spin_lock(&cpu->rq_lock);
    if (cur->state != TASK_STATE_RUNNING)
        panic("task_sleep_ticks: task %u is not RUNNING", cur->id);
    if (list_contains(&cpu->sleepq, &cur->links.sleep))
        panic("task_sleep_ticks: task %u already sleeping", cur->id);

    cur->wait.queue = NULL;
    cur->wait.timed = true;
    cur->wait.deadline_ticks = atomic_load_acquire_u32(&cpu->timer_ticks) + ticks;
    cur->cpu.wake_pending = false;
    cur->state = TASK_STATE_BLOCKED;
    list_insert_last(&cpu->sleepq, &cur->links.sleep);
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);

    task_block();

    /*
     * A blocked task can be migrated by task_set_affinity() or placed on a
     * different CPU when it wakes.  Clean up in the CPU that actually woke
     * this task.
     */
    cpu = this_cpu();
    flags = arch_irq_save();
    spin_lock(&cpu->rq_lock);
    if (list_contains(&cpu->sleepq, &cur->links.sleep))
        panic("task_sleep_ticks: task %u left on sleep queue", cur->id);
    cur->wait.timed = false;
    cur->wait.deadline_ticks = 0U;
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);
}

void task_sleep_until_ns(uint64_t deadline_ns)
{
    struct cpu *cpu;
    struct task *cur;
    uint64_t flags;
    uint64_t now;

    task_assert_can_block("task_sleep_until_ns");
    now = time_now_ns();
    if (deadline_ns <= now)
        return;

    /*
     * Precise hrtimer wakeups require the TSC-deadline one-shot path.  In
     * the periodic fallback, round up to the next tick and use the existing
     * tick sleep path.
     */
    if (!time_highres_available() || !timer_oneshot_enabled()) {
        uint64_t ticks = (deadline_ns - now + TIMER_TICK_PERIOD_NS - 1ULL) /
                         TIMER_TICK_PERIOD_NS;

        if (ticks == 0U)
            ticks = 1U;
        if (ticks > 0xFFFFFFFFULL)
            ticks = 0xFFFFFFFFULL;
        task_sleep_ticks((uint32_t)ticks);
        return;
    }

    cpu = this_cpu();
    cur = cpu->current;
    flags = arch_irq_save();
    spin_lock(&cpu->rq_lock);
    if (cur->state != TASK_STATE_RUNNING)
        panic("task_sleep_until_ns: task %u is not RUNNING", cur->id);
    if (cur->timing.hrtimer_deadline_ns != 0U ||
        list_contains(&cpu->hrtimerq, &cur->links.hrtimer))
        panic("task_sleep_until_ns: task %u already has a hi-res sleep",
              cur->id);
    if (list_contains(&cpu->sleepq, &cur->links.sleep))
        panic("task_sleep_until_ns: task %u is already on tick sleepq",
              cur->id);

    cur->wait.queue = NULL;
    cur->wait.timed = false;
    cur->wait.deadline_ticks = 0U;
    cur->cpu.wake_pending = false;
    cur->timing.hrtimer_deadline_ns = deadline_ns;
    cur->timing.timer_irq_latency_ns = 0U;
    cur->state = TASK_STATE_BLOCKED;
    list_insert_last(&cpu->hrtimerq, &cur->links.hrtimer);
    timer_rearm_locked();
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);

    task_block();

    /* As in task_sleep_ticks(), clean up on the CPU that woke us. */
    cpu = this_cpu();
    flags = arch_irq_save();
    spin_lock(&cpu->rq_lock);
    if (list_contains(&cpu->hrtimerq, &cur->links.hrtimer)) {
        list_delete(&cpu->hrtimerq, &cur->links.hrtimer);
        cur->timing.hrtimer_deadline_ns = 0U;
    }
    if (cur->timing.hrtimer_deadline_ns != 0U)
        panic("task_sleep_until_ns: task %u deadline survived", cur->id);
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);
}

void task_sleep_tick(void)
{
    struct cpu *cpu = this_cpu();
    uint32_t now = atomic_load_acquire_u32(&cpu->timer_ticks);
    uint64_t flags;
    list_node_t *node;

    flags = arch_irq_save();
    spin_lock(&cpu->rq_lock);
    node = list_first(&cpu->sleepq);
    while (node != NULL) {
        list_node_t *next = list_node_next(node);
        struct task *task = list_node_parent(node, struct task, links.sleep);

        if (task->wait.timed &&
            timer_tick_reached(now, task->wait.deadline_ticks))
            sched_wake_locked(cpu, task);
        node = next;
    }
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);
}
