#include "task.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/switch.h"
#include "cpu.h"
#include "panic.h"
#include "sched.h"
#include "sched_class.h"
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

static void task_write_canary(struct task *task)
{
    *(volatile uint64_t *)(uintptr_t)task->stack_low = TASK_STACK_CANARY;
}

void task_init_boot(void)
{
    task_boot.sp = 0U;
    task_boot.stack_low = (uintptr_t)boot_stack_bottom;
    task_boot.stack_high = (uintptr_t)boot_stack_top;
    task_boot.state = TASK_STATE_RUNNING;
    task_boot.preempt_count = 0U;
    task_boot.on_cpu = true;
    task_boot.wake_pending = false;
    task_boot.switching_out = false;
    task_boot.sched_class = &sched_class_idle;
    task_boot.sched_policy = TASK_SCHED_NORMAL;
    task_boot.rt_priority = 0U;
    task_boot.pi_priority = 0U;
    task_boot.rt_slice = 0U;
    task_boot.pi_waiter_prio = 0U;
    task_boot.yield_requested = false;
    task_boot.rt_requeue_head = false;
    task_boot.on_rq = false;
    task_boot.weight = SCHED_WEIGHT_DEFAULT;
    task_boot.vruntime = 0U;
    task_boot.runtime_ticks = 0U;
    task_boot.wake_ns = 0U;
    task_boot.hrtimer_deadline_ns = 0U;
    task_boot.timer_irq_latency_ns = 0U;
    list_node_init(&task_boot.run_node);
    list_node_init(&task_boot.sleep_node);
    list_node_init(&task_boot.hrtimer_node);
    list_node_init(&task_boot.wait_node);
    task_boot.wait_queue = NULL;
    task_boot.wait_timed = false;
    task_boot.wait_deadline = 0U;
    task_boot.pi_blocked_on = NULL;
    list_init(&task_boot.held_rt_mutexes);
    task_boot.cpu_affinity = 0U;
    task_boot.pinned = true;
    task_boot.entry = NULL;
    task_boot.arg = NULL;
    task_boot.id = 0U;
    task_boot.name = "boot";
    task_write_canary(&task_boot);
}

static struct task *task_create_common(bool pinned, uint32_t cpu,
                                       void (*entry)(void *), void *arg,
                                       const char *name)
{
    struct task *task = NULL;

    if (entry == NULL)
        panic("task_create: null entry");
    if (cpu >= CONFIG_SMP_CPUS || cpu >= MAX_CPUS)
        panic("task_create: invalid cpu %u", cpu);

    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        if (task_pool[i].state == TASK_STATE_NEW) {
            task = &task_pool[i];
            break;
        }
    }
    if (task == NULL)
        return NULL;

    task->stack_low = (uintptr_t)&task_stacks[task - task_pool][0];
    task->stack_high = task->stack_low + TASK_STACK_SIZE;
    task->entry = entry;
    task->arg = arg;
    task->id = next_task_id++;
    task->name = name != NULL ? name : "task";
    task->state = TASK_STATE_NEW;
    task->preempt_count = 0U;
    task->on_cpu = false;
    task->wake_pending = false;
    task->switching_out = false;
    task->cpu_affinity = cpu;
    task->pinned = pinned;
    task->sched_class = &sched_class_fair;
    task->sched_policy = TASK_SCHED_NORMAL;
    task->rt_priority = 0U;
    task->pi_priority = 0U;
    task->rt_slice = 0U;
    task->pi_waiter_prio = 0U;
    task->yield_requested = false;
    task->rt_requeue_head = false;
    task->on_rq = false;
    task->weight = SCHED_WEIGHT_DEFAULT;
    task->vruntime = 0U;
    task->runtime_ticks = 0U;
    task->wake_ns = 0U;
    task->hrtimer_deadline_ns = 0U;
    task->timer_irq_latency_ns = 0U;
    list_node_init(&task->run_node);
    list_node_init(&task->sleep_node);
    list_node_init(&task->hrtimer_node);
    list_node_init(&task->wait_node);
    task->wait_queue = NULL;
    task->wait_timed = false;
    task->wait_deadline = 0U;
    task->pi_blocked_on = NULL;
    list_init(&task->held_rt_mutexes);

    task_write_canary(task);
    arch_task_init_context(task);
    task->state = TASK_STATE_READY;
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
    task->sched_policy = (uint8_t)policy;
    task->rt_priority = priority;
    task->pi_priority = 0U;
    task->rt_slice = 0U;
    task->sched_class = &sched_class_rt;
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
    task->state = TASK_STATE_RUNNING;
    task->preempt_count = 0U;
    task->on_cpu = true;
    task->wake_pending = false;
    task->switching_out = false;
    task->cpu_affinity = cpu;
    task->pinned = true;
    task->sched_class = &sched_class_idle;
    task->sched_policy = TASK_SCHED_NORMAL;
    task->rt_priority = 0U;
    task->pi_priority = 0U;
    task->rt_slice = 0U;
    task->pi_waiter_prio = 0U;
    task->yield_requested = false;
    task->rt_requeue_head = false;
    task->on_rq = false;
    task->weight = SCHED_WEIGHT_DEFAULT;
    task->vruntime = 0U;
    task->runtime_ticks = 0U;
    task->wake_ns = 0U;
    task->hrtimer_deadline_ns = 0U;
    task->timer_irq_latency_ns = 0U;
    list_node_init(&task->run_node);
    list_node_init(&task->sleep_node);
    list_node_init(&task->hrtimer_node);
    list_node_init(&task->wait_node);
    task->wait_queue = NULL;
    task->wait_timed = false;
    task->wait_deadline = 0U;
    task->pi_blocked_on = NULL;
    list_init(&task->held_rt_mutexes);
    task->entry = NULL;
    task->arg = NULL;
    task->id = 0x80000000U | cpu;
    task->name = "ap-idle";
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
    panic("task %u entry returned", task->id);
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

void task_assert_can_block(const char *who)
{
    struct cpu *cpu = this_cpu();
    struct task *cur = cpu->current;

    if (who == NULL)
        who = "blocking call";
    if (cur == NULL)
        panic("%s: no current task", who);
    if (in_irq_context())
        panic("%s: called from IRQ context", who);
    if (cur == cpu->idle_task)
        panic("%s: idle task cannot block", who);
    if (cur->preempt_count != 0U)
        panic("%s: task %u has preempt_count=%u", who, cur->id,
              cur->preempt_count);
    if (cur->state != TASK_STATE_RUNNING)
        panic("%s: task %u is not RUNNING", who, cur->id);
    if (!arch_irq_enabled())
        panic("%s: blocking with interrupts disabled", who);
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
    if (cur->cpu_affinity != cpu->cpu_index)
        panic("task_prepare_block: task %u affinity mismatch", cur->id);

    spin_lock(&cpu->rq_lock);
    if (cur->state != TASK_STATE_RUNNING)
        panic("task_prepare_block: task %u is not RUNNING", cur->id);
    if (list_contains(wait_list, &cur->wait_node))
        panic("task_prepare_block: task %u already on wait list", cur->id);
    if (list_contains(&cpu->sleepq, &cur->sleep_node))
        panic("task_prepare_block: task %u already on sleep queue", cur->id);

    cur->state = TASK_STATE_BLOCKED;
    cur->wake_pending = false;
    cur->wait_queue = wq;
    cur->wait_timed = timed;
    cur->wait_deadline = timed ? deadline : 0U;
    list_insert_last(wait_list, &cur->wait_node);
    if (timed)
        list_insert_last(&cpu->sleepq, &cur->sleep_node);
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
    if (list_contains(&cpu->sleepq, &cur->sleep_node))
        panic("task_sleep_ticks: task %u already sleeping", cur->id);

    cur->wait_queue = NULL;
    cur->wait_timed = true;
    cur->wait_deadline = atomic_load_acquire_u32(&cpu->timer_ticks) + ticks;
    cur->wake_pending = false;
    cur->state = TASK_STATE_BLOCKED;
    list_insert_last(&cpu->sleepq, &cur->sleep_node);
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);

    task_block();

    flags = arch_irq_save();
    spin_lock(&cpu->rq_lock);
    if (list_contains(&cpu->sleepq, &cur->sleep_node))
        panic("task_sleep_ticks: task %u left on sleep queue", cur->id);
    cur->wait_timed = false;
    cur->wait_deadline = 0U;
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
    if (cur->hrtimer_deadline_ns != 0U ||
        list_contains(&cpu->hrtimerq, &cur->hrtimer_node))
        panic("task_sleep_until_ns: task %u already has a hi-res sleep",
              cur->id);
    if (list_contains(&cpu->sleepq, &cur->sleep_node))
        panic("task_sleep_until_ns: task %u is already on tick sleepq",
              cur->id);

    cur->wait_queue = NULL;
    cur->wait_timed = false;
    cur->wait_deadline = 0U;
    cur->wake_pending = false;
    cur->hrtimer_deadline_ns = deadline_ns;
    cur->timer_irq_latency_ns = 0U;
    cur->state = TASK_STATE_BLOCKED;
    list_insert_last(&cpu->hrtimerq, &cur->hrtimer_node);
    timer_rearm_locked();
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);

    task_block();

    flags = arch_irq_save();
    spin_lock(&cpu->rq_lock);
    if (list_contains(&cpu->hrtimerq, &cur->hrtimer_node)) {
        list_delete(&cpu->hrtimerq, &cur->hrtimer_node);
        cur->hrtimer_deadline_ns = 0U;
    }
    if (cur->hrtimer_deadline_ns != 0U)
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
        struct task *task = list_node_parent(node, struct task, sleep_node);

        if (task->wait_timed &&
            timer_tick_reached(now, task->wait_deadline))
            sched_wake_locked(cpu, task);
        node = next;
    }
    spin_unlock(&cpu->rq_lock);
    arch_irq_restore(flags);
}
