#include "task.h"

#include "atomic.h"
#include "hrtimer.h"
#include "kernel_cpu.h"
#include "kernel_port.h"
#include "panic.h"
#include "sched.h"
#include "sched_class.h"
#include "spinlock.h"
#include "task_ext.h"
#include "time.h"
#include "timer.h"
#include "types.h"
#include "waitqueue.h"

#define TASK_STACK_SIZE   16384U
#define MAX_TASKS         16U
#define TASK_STACK_CANARY 0x5A5A5A5A5A5A5A5AULL

STATIC_ASSERT((TASK_STACK_SIZE % 16U) == 0, "task stacks must be 16-byte aligned at the top");

struct task task_boot;

/*
 * 当前 main 保持静态任务池，因此扩展池与任务槽一一对应，boot/AP idle 也有
 * 静态扩展对象。以后支持动态任务时，执行域创建路径可以改为分配 ext，并由
 * ops->release 归还；调度核心只依赖 task->ext 指针。
 */
static struct kthread_ext task_boot_ext;
static struct task task_pool[MAX_TASKS];
static struct kthread_ext task_ext_pool[MAX_TASKS];
static struct task ap_idle_tasks[MAX_CPUS];
static struct kthread_ext ap_idle_exts[MAX_CPUS];
static uint8_t task_stacks[MAX_TASKS][TASK_STACK_SIZE] ALIGNED(16);
static uint32_t next_task_id = 1U;
static spinlock_t task_pool_lock = SPINLOCK_INIT;
static wait_queue_t task_join_wq; /* 由 task_init_boot() 初始化 */

static void task_write_canary(struct task *task)
{
    *(volatile uint64_t *)(uintptr_t)task->stack_low = TASK_STACK_CANARY;
}

/*
 * 初始化 boot、AP idle 与池任务共用的可变字段。栈边界/sp、身份信息、
 * 执行域扩展和特定于调度类的策略由调用方在调用本函数前后设置；把默认值
 * 集中放在这里，可以避免新增字段只在三种任务类型之一中被初始化。
 */
static void task_init_state(struct task *task, const struct sched_class *class, uint32_t cpu, bool pinned, bool on_cpu,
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

    task->ext = NULL;
}

void task_init_boot(void)
{
    uintptr_t stack_low;
    uintptr_t stack_high;

    /* 在 BSP 启动初始化执行之前，不会有任务退出或被 join。 */
    wait_queue_init(&task_join_wq);
    port_boot_stack_bounds(&stack_low, &stack_high);
    if (stack_low == 0U || stack_high <= stack_low)
        panic("task_init_boot: invalid boot stack");
    task_boot.sp = 0U;
    task_boot.stack_low = stack_low;
    task_boot.stack_high = stack_high;
    task_boot.entry = NULL;
    task_boot.arg = NULL;
    task_boot.id = 0U;
    task_boot.name = "boot";
    task_init_state(&task_boot, &sched_class_idle, 0U, true, true, TASK_STATE_RUNNING);
    task_ext_init_kthread(&task_boot_ext);
    task_boot.ext = &task_boot_ext.base;
    task_write_canary(&task_boot);
}

static void task_attr_validate(const struct task_attr *attr)
{
    if (attr == NULL)
        panic("task_create: null task attribute");
    if (attr->cpu >= CONFIG_SMP_CPUS || attr->cpu >= MAX_CPUS)
        panic("task_create: invalid cpu %u", attr->cpu);
    if (attr->policy != TASK_SCHED_NORMAL &&
        attr->policy != TASK_SCHED_FIFO &&
        attr->policy != TASK_SCHED_RR)
        panic("task_create: invalid policy %u", (uint32_t)attr->policy);
    if (attr->policy == TASK_SCHED_NORMAL) {
        if (attr->rt_priority != 0U)
            panic("task_create: fair task has rt priority %u", attr->rt_priority);
        return;
    }
    if (attr->rt_priority < SCHED_RT_PRIO_MIN || attr->rt_priority > SCHED_RT_PRIO_MAX)
        panic("task_create: invalid priority %u", attr->rt_priority);
    if (!attr->pinned)
        panic("task_create: RT task must be pinned");
}

static struct task *task_create_common(const struct task_attr *attr, void (*entry)(void *), void *arg,
                                       const char *name)
{
    struct task *task = NULL;
    uint32_t index;
    uint64_t flags;

    if (entry == NULL)
        panic("task_create: null entry");
    task_attr_validate(attr);

    /*
     * 任务池是所有 CPU 共享的单例状态。在槽位选择和初始化期间一直持有
     * 此锁，也使创建过程与 task_join() 复用已死亡槽位的过程串行化。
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

    index = (uint32_t)(task - task_pool);

    task->stack_low = (uintptr_t)&task_stacks[index][0];
    task->stack_high = task->stack_low + TASK_STACK_SIZE;
    task->entry = entry;
    task->arg = arg;
    task->id = next_task_id++;
    task->name = name != NULL ? name : "task";
    task_init_state(task, &sched_class_fair, attr->cpu, attr->pinned, false, TASK_STATE_NEW);
    if (attr->policy == TASK_SCHED_FIFO || attr->policy == TASK_SCHED_RR) {
        task->sched.policy = (uint8_t)attr->policy;
        task->sched.rt_priority = attr->rt_priority;
        task->sched.rt_slice = 0U;
        task->sched.class = &sched_class_rt;
    }
    task_ext_init_kthread(&task_ext_pool[index]);
    task->ext = &task_ext_pool[index].base;

    task_write_canary(task);
    port_task_init_context(task);
    task->state = TASK_STATE_READY;
    spin_unlock_irqrestore(&task_pool_lock, flags);
    return task;
}

struct task *task_create_kthread(void (*entry)(void *), void *arg,
                                 const struct task_attr *attr,
                                 const char *name)
{
    return task_create_common(attr, entry, arg, name);
}

struct task *task_create_on(uint32_t cpu, void (*entry)(void *), void *arg, const char *name)
{
    struct task_attr attr = {
        .cpu = cpu,
        .pinned = true,
        .policy = TASK_SCHED_NORMAL,
        .rt_priority = 0U,
    };

    return task_create_kthread(entry, arg, &attr, name);
}

struct task *task_create_unpinned(void (*entry)(void *), void *arg, const char *name)
{
    struct task_attr attr = {
        .cpu = port_this_cpu()->cpu_index,
        .pinned = false,
        .policy = TASK_SCHED_NORMAL,
        .rt_priority = 0U,
    };

    return task_create_kthread(entry, arg, &attr, name);
}

struct task *task_create(void (*entry)(void *), void *arg, const char *name)
{
    return task_create_on(port_this_cpu()->cpu_index, entry, arg, name);
}

struct task *task_create_rt_on(uint32_t cpu, enum task_sched_policy policy, uint8_t priority, void (*entry)(void *),
                               void *arg, const char *name)
{
    struct task_attr attr;

    if (policy != TASK_SCHED_FIFO && policy != TASK_SCHED_RR)
        panic("task_create_rt_on: invalid policy %u", (uint32_t)policy);
    if (priority < SCHED_RT_PRIO_MIN || priority > SCHED_RT_PRIO_MAX)
        panic("task_create_rt_on: invalid priority %u", priority);

    attr.cpu = cpu;
    attr.pinned = true;
    attr.policy = policy;
    attr.rt_priority = priority;
    return task_create_kthread(entry, arg, &attr, name);
}

struct task *task_create_rt(enum task_sched_policy policy, uint8_t priority, void (*entry)(void *), void *arg,
                            const char *name)
{
    return task_create_rt_on(port_this_cpu()->cpu_index, policy, priority, entry, arg, name);
}

struct task *task_init_ap_idle(uint32_t cpu, uintptr_t stack_low, uintptr_t stack_high)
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
    task_init_state(task, &sched_class_idle, cpu, true, true, TASK_STATE_RUNNING);
    task_ext_init_kthread(&ap_idle_exts[cpu]);
    task->ext = &ap_idle_exts[cpu].base;
    task_write_canary(task);
    return task;
}

/*
 * 新任务首次运行时由架构 trampoline 调用。此时任务已经是
 * TASK_STATE_RUNNING（切换路径在切换到这里之前已将其置位）。
 */
NORETURN void task_bootstrap(struct task *task)
{
    /* 为被替换的任务完成 switch-out 签收。 */
    sched_finish_switch();

    if (task == NULL || task->entry == NULL)
        panic("task_bootstrap: invalid task");

    if (task->state != TASK_STATE_RUNNING)
        panic("task_bootstrap: task %u is not RUNNING", task->id);

    /*
     * 阶段 4：新的内核任务以可抢占状态启动。需要沿用旧中断关闭切换契约的
     * 阶段 2/3 自测任务，会在入口处立即关闭中断。
     */
    port_irq_enable();
    task->entry(task->arg);
    task_exit(0);
}

void task_switch_raw(struct task *prev, struct task *next)
{
    if (prev == NULL || next == NULL)
        panic("task_switch_raw: null task");
    if (prev == next)
        panic("task_switch_raw: prev == next");
    if (port_irq_enabled())
        panic("task_switch_raw: interrupts must be disabled");

    port_context_switch(prev, next);
}

void task_switch(struct task *prev, struct task *next)
{
    if (prev == NULL || next == NULL)
        panic("task_switch: null task");
    if (prev == next)
        panic("task_switch: prev == next");
    if (port_irq_enabled())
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

    return *(const volatile uint64_t *)(uintptr_t)task->stack_low == TASK_STACK_CANARY;
}

/* 供可能从普通任务中阻塞或退出的 API 共用的上下文检查。 */
static struct task *task_current_running(const char *who)
{
    struct cpu *cpu;
    struct task *cur;
    uint64_t flags;

    if (who == NULL)
        who = "task operation";

    /*
     * 读取 port_this_cpu() 与 current 必须原子于抢占。否则任务可能在两条加载
     * 指令之间被切走并在另一个 CPU 上恢复，随后读到旧 CPU 的 current，
     * 把校验和后续阻塞操作建立在一个错误的任务上。
     */
    flags = port_irq_save();
    cpu = port_this_cpu();
    cur = cpu->current;
    if (cur == NULL)
        panic("%s: no current task", who);
    if (port_in_irq_context())
        panic("%s: called from IRQ context", who);
    if (cur == cpu->idle_task)
        panic("%s: idle task cannot block or exit", who);
    if (cur->preempt_count != 0U)
        panic("%s: task %u has preempt_count=%u", who, cur->id, cur->preempt_count);
    if (cur->state != TASK_STATE_RUNNING)
        panic("%s: task %u is not RUNNING", who, cur->id);
    if (!port_irq_flags_enabled(flags))
        panic("%s: interrupts disabled", who);
    port_irq_restore(flags);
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
 * join 等待队列的条件。exit.done 由下方的更新回调在同一把等待队列锁下
 * 写入，因此等待者不会错过该事件。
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
     * sched_finish_switch() 已经清除 cpu.switching_out 和 finish_task：
     * 任务现在真正离开了自己的栈。在持有保护该条件的等待队列锁时，发布
     * done 并唤醒所有 join 等待者。
     */
    wait_queue_signal_all(&task_join_wq, task_exit_mark_done, task);
}

/*
 * 将完全回收的槽位归还任务池。调用方持有 task_pool_lock；目标任务已经
 * DEAD 且离开 CPU，因此不再挂有任何调度器链表节点。执行域扩展已由
 * task_join() 在锁外 release，身份信息会被有意清除；栈内容则有意留给
 * 下一次 task_create()；canary 已由 task_join() 检查过。
 */
static void task_release_slot_locked(struct task *task)
{
    uint32_t old_cpu = task->cpu.affinity;

    task_init_state(task, &sched_class_fair, old_cpu, true, false, TASK_STATE_NEW);
    task->sp = 0U;
    task->entry = NULL;
    task->arg = NULL;
    task->id = 0U;
    task->name = NULL;
}

NORETURN void task_exit(int status)
{
    struct cpu *cpu;
    struct task *cur;
    struct task_ext *ext;
    uint64_t flags;

    cur = task_current_running("task_exit");
    if (list_count(&cur->pi.held_locks) != 0)
        panic("task_exit: task %u still holds rt_mutex", cur->id);
    if (!task_check_canary(cur))
        panic("task_exit: task %u stack canary corrupted", cur->id);

    ext = cur->ext;
    if (ext == NULL || ext->ops == NULL)
        panic("task_exit: task %u has no execution extension", cur->id);
    if (ext->ops->detach != NULL)
        ext->ops->detach(cur);

    /*
     * 在本地 rq_lock 下发布僵尸状态，然后切换出去。下一个任务会调用
     * sched_finish_switch()，只有这次签收才会发布 exit.done，因此任何
     * join 等待者都无法在该任务最后一次从栈上恢复寄存器之前回收其栈。
     * task_exit() 永不返回。
     */
    /* 校验期间任务可能已被抢占并迁移，关中断后再取当前 CPU。 */
    flags = port_irq_save();
    cpu = port_this_cpu();
    spin_lock(&cpu->rq_lock);
    if (cur->state != TASK_STATE_RUNNING)
        panic("task_exit: task %u is not RUNNING", cur->id);
    cur->exit.status = status;
    cur->state = TASK_STATE_DEAD;
    spin_unlock(&cpu->rq_lock);
    sched_schedule();
    port_irq_restore(flags);
    panic("task_exit: task %u returned after switch", cur->id);
}

bool task_join(struct task *target, int *status)
{
    struct task *cur;
    struct task_ext *ext;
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
     * 在阻塞之前先认领目标，避免第二个 join 等待者与回收操作竞争。空闲
     * 槽位无效；仍存活的任务可以在退出前被 join。任务池按槽位地址识别任务
     * 且没有 generation：如果旧指针的槽位已被新任务复用，调用者无法与合法
     * 指针区分，因此 join 成功后必须丢弃旧指针。在 exit.done 发布之前，
     * 目标不会被回收。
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
    if (target->state != TASK_STATE_DEAD || !target->exit.done || target->cpu.on_cpu || target->cpu.switching_out) {
        panic("task_join: task %u not fully dead (state=%u done=%u on_cpu=%u sw=%u)", target->id,
              (uint32_t)target->state, target->exit.done ? 1U : 0U, target->cpu.on_cpu ? 1U : 0U,
              target->cpu.switching_out ? 1U : 0U);
    }
    exit_status = target->exit.status;
    ext = target->ext;
    if (ext == NULL || ext->ops == NULL)
        panic("task_join: task %u has no execution extension", target->id);
    target->ext = NULL;
    spin_unlock_irqrestore(&task_pool_lock, flags);

    /*
     * 执行域的最终清理可能获取 process/VM 锁或释放内存，因此放在任务池锁
     * 之外。此时目标的 exit.done 已置位、槽位仍为 DEAD 且已被本次 join
     * 认领，创建路径无法复用该槽位；清理完成后才归还槽位。
     */
    if (ext->ops->release != NULL)
        ext->ops->release(ext);

    spin_lock_irqsave(&task_pool_lock, &flags);
    if (target->state != TASK_STATE_DEAD || !target->exit.done || target->cpu.on_cpu ||
        target->cpu.switching_out)
        panic("task_join: task %u changed during extension release", target->id);
    task_release_slot_locked(target);
    spin_unlock_irqrestore(&task_pool_lock, flags);

    if (status != NULL)
        *status = exit_status;
    return true;
}

void task_prepare_block(list_t *wait_list, struct wait_queue *wq, bool timed, uint32_t deadline)
{
    struct cpu *cpu = port_this_cpu();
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
    struct cpu *cpu;
    struct task *cur;
    uint64_t flags;

    /* 与 task_exit() 相同：先关中断，保证 CPU/current 快照不会跨迁移。 */
    flags = port_irq_save();
    cpu = port_this_cpu();
    cur = cpu->current;

    if (cur == NULL)
        panic("task_block: no current task");
    if (cur == cpu->idle_task)
        panic("task_block: idle task cannot block");
    if (port_in_irq_context())
        panic("task_block: called from IRQ context");
    if (cur->preempt_count != 0U)
        panic("task_block: task %u has preempt_count=%u", cur->id, cur->preempt_count);
    if (!port_irq_flags_enabled(flags))
        panic("task_block: blocking with interrupts disabled");

    /*
     * 在到达这里之前，一次唤醒或 trap 返回可能已经将该任务调度走又调度
     * 回来；此时它是 RUNNING，已经不必再睡眠。在仍处于 on_cpu 时记录的
     * wake_pending 会由 sched_schedule() 在本地 rq_lock 下处理。
     */
    if (cur->state == TASK_STATE_RUNNING) {
        port_irq_restore(flags);
        return;
    }
    if (cur->state != TASK_STATE_BLOCKED)
        panic("task_block: task %u is in state %u", cur->id, (uint32_t)cur->state);

    if (cur->state == TASK_STATE_BLOCKED)
        sched_schedule();
    else if (cur->state != TASK_STATE_RUNNING)
        panic("task_block: task %u entered state %u", cur->id, (uint32_t)cur->state);
    port_irq_restore(flags);
}

bool task_unblock(struct task *task)
{
    if (task == NULL)
        panic("task_unblock: null task");
    return sched_unblock(task);
}

void task_sleep_ticks(uint32_t ticks)
{
    struct cpu *cpu;
    struct task *cur;
    uint64_t flags;

    task_assert_can_block("task_sleep_ticks");
    if (ticks == 0U)
        return;

    /* 进入阻塞前必须用当前 CPU 的 sleepq；关中断后再取 CPU/current。 */
    flags = port_irq_save();
    cpu = port_this_cpu();
    cur = cpu->current;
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
    port_irq_restore(flags);

    task_block();

    /*
     * 阻塞任务可能被 task_set_affinity() 迁移，或者在唤醒时被放置到另一个
     * CPU。清理工作要在实际唤醒该任务的 CPU 上进行。
     */
    flags = port_irq_save();
    cpu = port_this_cpu();
    spin_lock(&cpu->rq_lock);
    if (list_contains(&cpu->sleepq, &cur->links.sleep))
        panic("task_sleep_ticks: task %u left on sleep queue", cur->id);
    cur->wait.timed = false;
    cur->wait.deadline_ticks = 0U;
    spin_unlock(&cpu->rq_lock);
    port_irq_restore(flags);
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
     * 精确的 hrtimer 唤醒需要 TSC-deadline one-shot 路径。在周期回退模式
     * 下，将等待时间向上取整到下一个 tick，并沿用现有的 tick 睡眠路径。
     */
    if (!time_highres_available() || !timer_oneshot_enabled()) {
        uint64_t ticks = (deadline_ns - now + TIMER_TICK_PERIOD_NS - 1ULL) / TIMER_TICK_PERIOD_NS;

        if (ticks == 0U)
            ticks = 1U;
        if (ticks > 0xFFFFFFFFULL)
            ticks = 0xFFFFFFFFULL;
        task_sleep_ticks((uint32_t)ticks);
        return;
    }

    /* hrtimerq 也同样属于当前 CPU；先关中断再取 CPU/current。 */
    flags = port_irq_save();
    cpu = port_this_cpu();
    cur = cpu->current;
    spin_lock(&cpu->rq_lock);
    if (cur->state != TASK_STATE_RUNNING)
        panic("task_sleep_until_ns: task %u is not RUNNING", cur->id);
    if (cur->timing.hrtimer_deadline_ns != 0U || list_contains(&cpu->hrtimerq, &cur->links.hrtimer))
        panic("task_sleep_until_ns: task %u already has a hi-res sleep", cur->id);
    if (list_contains(&cpu->sleepq, &cur->links.sleep))
        panic("task_sleep_until_ns: task %u is already on tick sleepq", cur->id);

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
    port_irq_restore(flags);

    task_block();

    /* 与 task_sleep_ticks() 一样，在唤醒我们的 CPU 上执行清理。 */
    flags = port_irq_save();
    cpu = port_this_cpu();
    spin_lock(&cpu->rq_lock);
    if (list_contains(&cpu->hrtimerq, &cur->links.hrtimer)) {
        list_delete(&cpu->hrtimerq, &cur->links.hrtimer);
        cur->timing.hrtimer_deadline_ns = 0U;
    }
    if (cur->timing.hrtimer_deadline_ns != 0U)
        panic("task_sleep_until_ns: task %u deadline survived", cur->id);
    spin_unlock(&cpu->rq_lock);
    port_irq_restore(flags);
}

void task_sleep_tick(void)
{
    struct cpu *cpu = port_this_cpu();
    uint32_t now = atomic_load_acquire_u32(&cpu->timer_ticks);
    uint64_t flags;
    list_node_t *node;

    flags = port_irq_save();
    spin_lock(&cpu->rq_lock);
    node = list_first(&cpu->sleepq);
    while (node != NULL) {
        list_node_t *next = list_node_next(node);
        struct task *task = list_node_parent(node, struct task, links.sleep);

        if (task->wait.timed && timer_tick_reached(now, task->wait.deadline_ticks))
            sched_wake_locked(cpu, task);
        node = next;
    }
    spin_unlock(&cpu->rq_lock);
    port_irq_restore(flags);
}
