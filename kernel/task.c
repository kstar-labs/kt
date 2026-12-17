#include "kt/task.h"
#include "kt/host.h"

#include "kt/atomic.h"
#include "kt/hrtimer.h"
#include "kt/kernel_cpu.h"
#include "kt/kernel_port.h"
#include "kt/sched.h"
#include "kt/sched_class.h"
#include "kt/spinlock.h"
#include "kt/task_ext.h"
#include "kt/time.h"
#include "kt/timer.h"
#include "kt/types.h"
#include "kt/waitqueue.h"

#define TASK_STACK_SIZE   KT_CONFIG_TASK_STACK_SIZE
#define MAX_TASKS         KT_CONFIG_MAX_TASKS
#define TASK_STACK_CANARY 0x5A5A5A5A5A5A5A5AULL

KT_STATIC_ASSERT((TASK_STACK_SIZE % 16U) == 0, "task stacks must be 16-byte aligned at the top");

struct kt_task kt_task_boot;

/*
 * 普通任务使用可替换的存储池：默认是这里的静态数组，宿主也可以在
 * kt_task_init_boot() 之前通过 kt_task_storage_configure() 提供自己的
 * task/kthread-ext/stack 数组。boot 和 AP idle 任务不在这个池中。
 */
static struct kt_kthread_ext task_boot_ext;
static struct kt_task default_task_pool[MAX_TASKS];
static struct kt_kthread_ext default_task_ext_pool[MAX_TASKS];
static struct kt_task ap_idle_tasks[KT_MAX_CPUS];
static struct kt_kthread_ext ap_idle_exts[KT_MAX_CPUS];
static uint8_t default_task_stacks[MAX_TASKS][TASK_STACK_SIZE] KT_ALIGNED(16);
static struct kt_task *task_pool = default_task_pool;
static struct kt_kthread_ext *task_ext_pool = default_task_ext_pool;
static uint8_t *task_stacks = &default_task_stacks[0][0];
static uint32_t task_pool_count = MAX_TASKS;
static uint32_t task_stack_size = TASK_STACK_SIZE;
static bool task_storage_in_use;
static uint32_t next_task_id = 1U;
static kt_spinlock_t task_pool_lock = KT_SPINLOCK_INIT;
static kt_wait_queue_t task_join_wq; /* 由 kt_task_init_boot() 初始化 */

static void task_write_canary(struct kt_task *task)
{
    *(volatile uint64_t *)(uintptr_t)task->stack_low = TASK_STACK_CANARY;
}

/*
 * 初始化 boot、AP idle 与池任务共用的可变字段。栈边界/sp、身份信息、
 * 执行域扩展和特定于调度类的策略由调用方在调用本函数前后设置；把默认值
 * 集中放在这里，可以避免新增字段只在三种任务类型之一中被初始化。
 */
static void task_init_state(struct kt_task *task, const struct kt_sched_class *class, uint32_t cpu, bool pinned, bool on_cpu,
                            enum kt_task_state state)
{
    task->state = state;
    task->preempt_count = 0U;

    task->cpu.affinity = cpu;
    task->cpu.pinned = pinned;
    task->cpu.on_cpu = on_cpu;
    task->cpu.wake_pending = false;
    task->cpu.switching_out = false;

    task->sched.class = class;
    task->sched.weight = KT_SCHED_WEIGHT_DEFAULT;
    task->sched.vruntime = 0U;
    task->sched.runtime_ticks = 0U;
    task->sched.policy = KT_TASK_SCHED_NORMAL;
    task->sched.rt_priority = 0U;
    task->sched.rt_slice = 0U;
    task->sched.on_rq = false;
    task->sched.yield_requested = false;
    task->sched.rt_requeue_head = false;

    task->pi.blocked_on = NULL;
    kt_list_init(&task->pi.held_locks);
    task->pi.priority = 0U;
    task->pi.waiter_prio = 0U;
    task->pi.waiting = 0U;

    task->wait.queue = NULL;
    task->wait.deadline_ticks = 0U;
    task->wait.timed = false;

    task->timing.wake_ns = 0U;
    task->timing.hrtimer_deadline_ns = 0U;
    task->timing.timer_irq_latency_ns = 0U;

    kt_list_node_init(&task->links.run);
    kt_list_node_init(&task->links.sleep);
    kt_list_node_init(&task->links.wait);
    kt_list_node_init(&task->links.hrtimer);

    task->exit.status = 0;
    task->exit.done = false;
    task->exit.claimed = false;

    task->ext = NULL;
}

bool kt_task_storage_configure(const struct kt_task_storage *storage)
{
    uint64_t flags;

    if (storage == NULL || storage->tasks == NULL ||
        storage->kthread_exts == NULL || storage->stacks == NULL)
        return false;
    if (storage->task_count == 0U || storage->stack_size == 0U)
        return false;
    if ((storage->stack_size % 16U) != 0U)
        return false;
    if (((uintptr_t)storage->tasks % _Alignof(struct kt_task)) != 0U)
        return false;
    if (((uintptr_t)storage->kthread_exts % _Alignof(struct kt_kthread_ext)) != 0U)
        return false;
    if (((uintptr_t)storage->stacks % 16U) != 0U)
        return false;

    flags = kt_port_irq_save();
    kt_spin_lock(&task_pool_lock);
    if (task_storage_in_use) {
        kt_spin_unlock(&task_pool_lock);
        kt_port_irq_restore(flags);
        return false;
    }

    task_pool = storage->tasks;
    task_ext_pool = storage->kthread_exts;
    task_stacks = storage->stacks;
    task_pool_count = storage->task_count;
    task_stack_size = storage->stack_size;
    for (uint32_t i = 0U; i < task_pool_count; i++) {
        task_pool[i].state = KT_TASK_STATE_NEW;
        task_pool[i].generation = 0U;
    }

    kt_spin_unlock(&task_pool_lock);
    kt_port_irq_restore(flags);
    return true;
}

void kt_task_init_boot(void)
{
    uintptr_t stack_low;
    uintptr_t stack_high;

    /* 从这一刻起，普通任务池的存储不再允许更换。 */
    task_storage_in_use = true;

    /* 在 BSP 启动初始化执行之前，不会有任务退出或被 join。 */
    kt_wait_queue_init(&task_join_wq);
    kt_port_boot_stack_bounds(&stack_low, &stack_high);
    if (stack_low == 0U || stack_high <= stack_low)
        kt_host_panic("task_init_boot: invalid boot stack");
    kt_task_boot.sp = 0U;
    kt_task_boot.stack_low = stack_low;
    kt_task_boot.stack_high = stack_high;
    kt_task_boot.entry = NULL;
    kt_task_boot.arg = NULL;
    kt_task_boot.id = 0U;
    kt_task_boot.generation = 1U;
    kt_task_boot.name = "boot";
    task_init_state(&kt_task_boot, &kt_sched_class_idle, 0U, true, true, KT_TASK_STATE_RUNNING);
    kt_task_ext_init_kthread(&task_boot_ext);
    kt_task_boot.ext = &task_boot_ext.base;
    task_write_canary(&kt_task_boot);
}

static void task_attr_validate(const struct kt_task_attr *attr)
{
    if (attr == NULL)
        kt_host_panic("task_create: null task attribute");
    if (attr->cpu >= KT_CONFIG_SMP_CPUS || attr->cpu >= KT_MAX_CPUS)
        kt_host_panic("task_create: invalid cpu %u", attr->cpu);
    if (attr->policy != KT_TASK_SCHED_NORMAL &&
        attr->policy != KT_TASK_SCHED_FIFO &&
        attr->policy != KT_TASK_SCHED_RR)
        kt_host_panic("task_create: invalid policy %u", (uint32_t)attr->policy);
    if (attr->policy == KT_TASK_SCHED_NORMAL) {
        if (attr->rt_priority != 0U)
            kt_host_panic("task_create: fair task has rt priority %u", attr->rt_priority);
        return;
    }
    if (attr->rt_priority < KT_SCHED_RT_PRIO_MIN || attr->rt_priority > KT_SCHED_RT_PRIO_MAX)
        kt_host_panic("task_create: invalid priority %u", attr->rt_priority);
    if (!attr->pinned)
        kt_host_panic("task_create: RT task must be pinned");
}

static struct kt_task *task_create_common(const struct kt_task_attr *attr, void (*entry)(void *), void *arg,
                                       struct kt_task_ext *ext, const char *name)
{
    struct kt_task *task = NULL;
    uint32_t index;
    uint64_t flags;

    if (entry == NULL)
        kt_host_panic("task_create: null entry");
    if (ext != NULL && ext->ops == NULL)
        kt_host_panic("task_create: extension has no ops");
    task_attr_validate(attr);

    /*
     * 任务池是所有 CPU 共享的单例状态。在槽位选择和初始化期间一直持有
     * 此锁，也使创建过程与 kt_task_join() 复用已死亡槽位的过程串行化。
     */
    kt_spin_lock_irqsave(&task_pool_lock, &flags);
    task_storage_in_use = true;
    for (uint32_t i = 0; i < task_pool_count; i++) {
        if (task_pool[i].state == KT_TASK_STATE_NEW) {
            task = &task_pool[i];
            break;
        }
    }
    if (task == NULL) {
        kt_spin_unlock_irqrestore(&task_pool_lock, flags);
        return NULL;
    }

    index = (uint32_t)(task - task_pool);

    task->stack_low = (uintptr_t)(task_stacks + (size_t)index * task_stack_size);
    task->stack_high = task->stack_low + task_stack_size;
    task->entry = entry;
    task->arg = arg;
    task->id = next_task_id++;
    task->generation++;
    if (task->generation == 0U)
        task->generation = 1U;
    task->name = name != NULL ? name : "task";
    task_init_state(task, &kt_sched_class_fair, attr->cpu, attr->pinned, false, KT_TASK_STATE_NEW);
    if (attr->policy == KT_TASK_SCHED_FIFO || attr->policy == KT_TASK_SCHED_RR) {
        task->sched.policy = (uint8_t)attr->policy;
        task->sched.rt_priority = attr->rt_priority;
        task->sched.rt_slice = 0U;
        task->sched.class = &kt_sched_class_rt;
    }
    if (ext == NULL) {
        kt_task_ext_init_kthread(&task_ext_pool[index]);
        task->ext = &task_ext_pool[index].base;
    } else {
        task->ext = ext;
    }

    task_write_canary(task);
    kt_port_task_init_context(task);
    task->state = KT_TASK_STATE_READY;
    kt_spin_unlock_irqrestore(&task_pool_lock, flags);
    return task;
}

struct kt_task *kt_task_create_kthread(void (*entry)(void *), void *arg,
                                 const struct kt_task_attr *attr,
                                 const char *name)
{
    return task_create_common(attr, entry, arg, NULL, name);
}

struct kt_task *kt_task_create_with_ext(void (*entry)(void *), void *arg,
                                 const struct kt_task_attr *attr,
                                 struct kt_task_ext *ext,
                                 const char *name)
{
    if (ext == NULL)
        kt_host_panic("task_create_with_ext: null extension");
    return task_create_common(attr, entry, arg, ext, name);
}

struct kt_task *kt_task_create_on(uint32_t cpu, void (*entry)(void *), void *arg, const char *name)
{
    struct kt_task_attr attr = {
        .cpu = cpu,
        .pinned = true,
        .policy = KT_TASK_SCHED_NORMAL,
        .rt_priority = 0U,
    };

    return kt_task_create_kthread(entry, arg, &attr, name);
}

struct kt_task *kt_task_create_unpinned(void (*entry)(void *), void *arg, const char *name)
{
    struct kt_task_attr attr = {
        .cpu = kt_port_this_cpu()->cpu_index,
        .pinned = false,
        .policy = KT_TASK_SCHED_NORMAL,
        .rt_priority = 0U,
    };

    return kt_task_create_kthread(entry, arg, &attr, name);
}

struct kt_task *kt_task_create(void (*entry)(void *), void *arg, const char *name)
{
    return kt_task_create_on(kt_port_this_cpu()->cpu_index, entry, arg, name);
}

struct kt_task *kt_task_create_rt_on(uint32_t cpu, enum kt_task_sched_policy policy, uint8_t priority, void (*entry)(void *),
                               void *arg, const char *name)
{
    struct kt_task_attr attr;

    if (policy != KT_TASK_SCHED_FIFO && policy != KT_TASK_SCHED_RR)
        kt_host_panic("task_create_rt_on: invalid policy %u", (uint32_t)policy);
    if (priority < KT_SCHED_RT_PRIO_MIN || priority > KT_SCHED_RT_PRIO_MAX)
        kt_host_panic("task_create_rt_on: invalid priority %u", priority);

    attr.cpu = cpu;
    attr.pinned = true;
    attr.policy = policy;
    attr.rt_priority = priority;
    return kt_task_create_kthread(entry, arg, &attr, name);
}

struct kt_task *kt_task_create_rt(enum kt_task_sched_policy policy, uint8_t priority, void (*entry)(void *), void *arg,
                            const char *name)
{
    return kt_task_create_rt_on(kt_port_this_cpu()->cpu_index, policy, priority, entry, arg, name);
}

struct kt_task *kt_task_init_ap_idle(uint32_t cpu, uintptr_t stack_low, uintptr_t stack_high)
{
    struct kt_task *task;

    if (cpu == 0U || cpu >= KT_CONFIG_SMP_CPUS || cpu >= KT_MAX_CPUS)
        kt_host_panic("task_init_ap_idle: invalid cpu %u", cpu);
    if (stack_low == 0U || stack_high <= stack_low)
        kt_host_panic("task_init_ap_idle: invalid stack bounds");

    task = &ap_idle_tasks[cpu];
    task->sp = 0U;
    task->stack_low = stack_low;
    task->stack_high = stack_high;
    task->entry = NULL;
    task->arg = NULL;
    task->id = 0x80000000U | cpu;
    task->generation = 1U;
    task->name = "ap-idle";
    task_init_state(task, &kt_sched_class_idle, cpu, true, true, KT_TASK_STATE_RUNNING);
    kt_task_ext_init_kthread(&ap_idle_exts[cpu]);
    task->ext = &ap_idle_exts[cpu].base;
    task_write_canary(task);
    return task;
}

/*
 * 新任务首次运行时由架构 trampoline 调用。此时任务已经是
 * KT_TASK_STATE_RUNNING（切换路径在切换到这里之前已将其置位）。
 */
KT_NORETURN void kt_task_bootstrap(struct kt_task *task)
{
    /* 为被替换的任务完成 switch-out 签收。 */
    kt_sched_finish_switch();

    if (task == NULL || task->entry == NULL)
        kt_host_panic("task_bootstrap: invalid task");

    if (task->state != KT_TASK_STATE_RUNNING)
        kt_host_panic("task_bootstrap: task %u is not RUNNING", task->id);

    /*
     * 阶段 4：新的内核任务以可抢占状态启动。需要沿用旧中断关闭切换契约的
     * 阶段 2/3 自测任务，会在入口处立即关闭中断。
     */
    kt_port_irq_enable();
    task->entry(task->arg);
    kt_task_exit(0);
}

void kt_task_switch_raw(struct kt_task *prev, struct kt_task *next)
{
    if (prev == NULL || next == NULL)
        kt_host_panic("task_switch_raw: null task");
    if (prev == next)
        kt_host_panic("task_switch_raw: prev == next");
    if (kt_port_irq_enabled())
        kt_host_panic("task_switch_raw: interrupts must be disabled");

    kt_port_context_switch(prev, next);
}

void kt_task_switch(struct kt_task *prev, struct kt_task *next)
{
    if (prev == NULL || next == NULL)
        kt_host_panic("task_switch: null task");
    if (prev == next)
        kt_host_panic("task_switch: prev == next");
    if (kt_port_irq_enabled())
        kt_host_panic("task_switch: interrupts must be disabled");
    if (prev->state != KT_TASK_STATE_RUNNING)
        kt_host_panic("task_switch: prev task %u is not RUNNING", prev->id);
    if (next->state != KT_TASK_STATE_READY)
        kt_host_panic("task_switch: next task %u is not READY", next->id);
    if (next->sp == 0U)
        kt_host_panic("task_switch: next task %u has no saved SP", next->id);

    prev->state = KT_TASK_STATE_READY;
    next->state = KT_TASK_STATE_RUNNING;
    kt_task_switch_raw(prev, next);
}

bool kt_task_check_canary(const struct kt_task *task)
{
    if (task == NULL || task->stack_low == 0U)
        return false;

    return *(const volatile uint64_t *)(uintptr_t)task->stack_low == TASK_STACK_CANARY;
}

/* 供可能从普通任务中阻塞或退出的 API 共用的上下文检查。 */
static struct kt_task *task_current_running(const char *who)
{
    struct kt_cpu *cpu;
    struct kt_task *cur;
    uint64_t flags;

    if (who == NULL)
        who = "task operation";

    /*
     * 读取 kt_port_this_cpu() 与 current 必须原子于抢占。否则任务可能在两条加载
     * 指令之间被切走并在另一个 CPU 上恢复，随后读到旧 CPU 的 current，
     * 把校验和后续阻塞操作建立在一个错误的任务上。
     */
    flags = kt_port_irq_save();
    cpu = kt_port_this_cpu();
    cur = cpu->current;
    if (cur == NULL)
        kt_host_panic("%s: no current task", who);
    if (kt_port_in_irq_context())
        kt_host_panic("%s: called from IRQ context", who);
    if (cur == cpu->idle_task)
        kt_host_panic("%s: idle task cannot block or exit", who);
    if (cur->preempt_count != 0U)
        kt_host_panic("%s: task %u has preempt_count=%u", who, cur->id, cur->preempt_count);
    if (cur->state != KT_TASK_STATE_RUNNING)
        kt_host_panic("%s: task %u is not RUNNING", who, cur->id);
    if (!kt_port_irq_flags_enabled(flags))
        kt_host_panic("%s: interrupts disabled", who);
    kt_port_irq_restore(flags);
    return cur;
}

void kt_task_assert_can_block(const char *who)
{
    (void)task_current_running(who != NULL ? who : "blocking call");
}

static bool task_is_pool_member(const struct kt_task *task)
{
    uintptr_t base = (uintptr_t)task_pool;
    uintptr_t bytes = (uintptr_t)task_pool_count * sizeof(struct kt_task);
    uintptr_t addr;

    if (task == NULL)
        return false;
    addr = (uintptr_t)task;
    if (addr < base || addr >= base + bytes)
        return false;
    return ((addr - base) % sizeof(struct kt_task)) == 0U;
}

/*
 * 句柄校验和锁定辅助。全部在 task_pool_lock 下调用；handle 的 slot 是池索引，
 * 不会再解引用任何外部保存的 task 指针。调用方在持有 task_pool_lock 期间不得
 * 等待或调度；句柄操作会在锁内调用不会睡眠的原始 task API。
 *
 * 锁序：task_pool_lock -> rq_lock。task_pool_lock 只在 task.c 使用，调度器不会
 * 在持有 rq_lock 时反向获取它；句柄操作必须复制这个约束。
 */
static bool task_handle_resolve_locked(struct kt_task_handle handle,
                                       struct kt_task **out)
{
    struct kt_task *task;

    if (out == NULL || handle.generation == 0U ||
        handle.slot >= task_pool_count)
        return false;
    task = &task_pool[handle.slot];
    if (task->state == KT_TASK_STATE_NEW ||
        task->generation != handle.generation)
        return false;
    *out = task;
    return true;
}

/*
 * 获取 task_pool_lock 并解析句柄。成功时返回 true 且锁仍由调用者持有，
 * flags 用于 kt_spin_unlock_irqrestore()；失败时已在内部释放锁。
 */
static bool task_handle_lock(struct kt_task_handle handle,
                             struct kt_task **out, uint64_t *flags)
{
    kt_spin_lock_irqsave(&task_pool_lock, flags);
    if (task_handle_resolve_locked(handle, out))
        return true;
    kt_spin_unlock_irqrestore(&task_pool_lock, *flags);
    return false;
}

/*
 * join 等待队列的条件。exit.done 由下方的更新回调在同一把等待队列锁下
 * 写入，因此等待者不会错过该事件。
 */
static bool task_exit_done(void *arg)
{
    struct kt_task *task = arg;

    return task->exit.done;
}

static void task_exit_mark_done(void *arg)
{
    struct kt_task *task = arg;

    task->exit.done = true;
}

void kt_task_exit_ready(struct kt_task *task)
{
    if (task == NULL || task->state != KT_TASK_STATE_DEAD)
        return;

    /*
     * kt_sched_finish_switch() 已经清除 cpu.switching_out 和 finish_task：
     * 任务现在真正离开了自己的栈。在持有保护该条件的等待队列锁时，发布
     * done 并唤醒所有 join 等待者。
     */
    kt_wait_queue_signal_all(&task_join_wq, task_exit_mark_done, task);
}

/*
 * 将完全回收的槽位归还任务池。调用方持有 task_pool_lock；目标任务已经
 * DEAD 且离开 CPU，因此不再挂有任何调度器链表节点。执行域扩展已由
 * kt_task_join() 在锁外 release，身份信息会被有意清除；栈内容则有意留给
 * 下一次 kt_task_create()；canary 已由 kt_task_join() 检查过。
 */
static void task_release_slot_locked(struct kt_task *task)
{
    uint32_t old_cpu = task->cpu.affinity;

    task_init_state(task, &kt_sched_class_fair, old_cpu, true, false, KT_TASK_STATE_NEW);
    task->sp = 0U;
    task->entry = NULL;
    task->arg = NULL;
    task->id = 0U;
    task->name = NULL;
    /* generation 有意保留；下一次分配同一槽位时递增，旧句柄因此失配。 */
}

KT_NORETURN void kt_task_exit(int status)
{
    struct kt_cpu *cpu;
    struct kt_task *cur;
    struct kt_task_ext *ext;
    uint64_t flags;

    cur = task_current_running("task_exit");
    if (kt_list_count(&cur->pi.held_locks) != 0)
        kt_host_panic("task_exit: task %u still holds rt_mutex", cur->id);
    if (!kt_task_check_canary(cur))
        kt_host_panic("task_exit: task %u stack canary corrupted", cur->id);

    ext = cur->ext;
    if (ext == NULL || ext->ops == NULL)
        kt_host_panic("task_exit: task %u has no execution extension", cur->id);
    if (ext->ops->detach != NULL)
        ext->ops->detach(cur);

    /*
     * 在本地 rq_lock 下发布僵尸状态，然后切换出去。下一个任务会调用
     * kt_sched_finish_switch()，只有这次签收才会发布 exit.done，因此任何
     * join 等待者都无法在该任务最后一次从栈上恢复寄存器之前回收其栈。
     * kt_task_exit() 永不返回。
     */
    /* 校验期间任务可能已被抢占并迁移，关中断后再取当前 CPU。 */
    flags = kt_port_irq_save();
    cpu = kt_port_this_cpu();
    kt_spin_lock(&cpu->rq_lock);
    if (cur->state != KT_TASK_STATE_RUNNING)
        kt_host_panic("task_exit: task %u is not RUNNING", cur->id);
    cur->exit.status = status;
    cur->state = KT_TASK_STATE_DEAD;
    kt_spin_unlock(&cpu->rq_lock);
    kt_sched_schedule();
    kt_port_irq_restore(flags);
    kt_host_panic("task_exit: task %u returned after switch", cur->id);
}

static void task_join_claimed(struct kt_task *target, int *status)
{
    struct kt_task_ext *ext;
    uint64_t flags;
    int exit_status;

    if (!kt_wait_queue_wait(&task_join_wq, task_exit_done, target, 0U))
        kt_host_panic("task_join: wait returned without exit for task %u", target->id);

    if (!kt_task_check_canary(target))
        kt_host_panic("task_join: task %u stack canary corrupted", target->id);

    kt_spin_lock_irqsave(&task_pool_lock, &flags);
    if (target->state != KT_TASK_STATE_DEAD || !target->exit.done || target->cpu.on_cpu || target->cpu.switching_out) {
        kt_host_panic("task_join: task %u not fully dead (state=%u done=%u on_cpu=%u sw=%u)", target->id,
              (uint32_t)target->state, target->exit.done ? 1U : 0U,
              target->cpu.on_cpu ? 1U : 0U, target->cpu.switching_out ? 1U : 0U);
    }
    exit_status = target->exit.status;
    ext = target->ext;
    if (ext == NULL || ext->ops == NULL)
        kt_host_panic("task_join: task %u has no execution extension", target->id);
    target->ext = NULL;
    kt_spin_unlock_irqrestore(&task_pool_lock, flags);

    /*
     * 执行域的最终清理可能获取 process/VM 锁或释放内存，因此放在任务池锁
     * 之外。此时目标的 exit.done 已置位、槽位仍为 DEAD 且已被本次 join
     * 认领，创建路径无法复用该槽位；清理完成后才归还槽位。
     */
    if (ext->ops->release != NULL)
        ext->ops->release(ext);

    kt_spin_lock_irqsave(&task_pool_lock, &flags);
    if (target->state != KT_TASK_STATE_DEAD || !target->exit.done || target->cpu.on_cpu ||
        target->cpu.switching_out)
        kt_host_panic("task_join: task %u changed during extension release", target->id);
    task_release_slot_locked(target);
    kt_spin_unlock_irqrestore(&task_pool_lock, flags);

    if (status != NULL)
        *status = exit_status;
}

bool kt_task_join(struct kt_task *target, int *status)
{
    struct kt_task *cur;
    uint64_t flags;

    if (target == NULL)
        kt_host_panic("task_join: null task");
    kt_task_assert_can_block("task_join");
    cur = kt_sched_current();
    if (target == cur)
        return false;
    if (!task_is_pool_member(target))
        return false;

    /*
     * 在阻塞之前先认领目标，避免第二个 join 等待者与回收操作竞争。空闲
     * 槽位无效；仍存活的任务可以在退出前被 join。这个裸指针 API 不校验
     * generation；跨生命周期引用应使用 kt_task_handle_join()。
     */
    kt_spin_lock_irqsave(&task_pool_lock, &flags);
    if (target->state == KT_TASK_STATE_NEW || target->exit.claimed) {
        kt_spin_unlock_irqrestore(&task_pool_lock, flags);
        return false;
    }
    target->exit.claimed = true;
    kt_spin_unlock_irqrestore(&task_pool_lock, flags);

    task_join_claimed(target, status);
    return true;
}

bool kt_task_handle_join(struct kt_task_handle handle, int *status)
{
    struct kt_task *cur;
    struct kt_task *target;
    uint64_t flags;

    kt_task_assert_can_block("task_handle_join");
    cur = kt_sched_current();
    if (!task_handle_lock(handle, &target, &flags))
        return false;
    if (target == cur || target->exit.claimed) {
        kt_spin_unlock_irqrestore(&task_pool_lock, flags);
        return false;
    }
    target->exit.claimed = true;
    kt_spin_unlock_irqrestore(&task_pool_lock, flags);

    task_join_claimed(target, status);
    return true;
}

bool kt_task_handle_from_task(struct kt_task *task, struct kt_task_handle *out)
{
    uint64_t flags;
    bool ok = false;

    if (out == NULL)
        return false;
    out->generation = 0U;
    out->slot = 0U;
    if (task == NULL)
        return false;

    kt_spin_lock_irqsave(&task_pool_lock, &flags);
    if (task_is_pool_member(task) && task->state != KT_TASK_STATE_NEW) {
        out->generation = task->generation;
        out->slot = (uint32_t)(task - task_pool);
        ok = true;
    }
    kt_spin_unlock_irqrestore(&task_pool_lock, flags);
    return ok;
}

bool kt_task_handle_from_current(struct kt_task_handle *out)
{
    return kt_task_handle_from_task(kt_sched_current(), out);
}

bool kt_task_handle_is_valid(struct kt_task_handle handle)
{
    struct kt_task *task;
    uint64_t flags;

    if (!task_handle_lock(handle, &task, &flags))
        return false;
    (void)task;
    kt_spin_unlock_irqrestore(&task_pool_lock, flags);
    return true;
}

bool kt_task_create_handle(const struct kt_task_attr *attr,
                           void (*entry)(void *), void *arg,
                           struct kt_task_ext *ext, const char *name,
                           struct kt_task_handle *out)
{
    struct kt_task *task;

    if (out == NULL)
        return false;
    out->generation = 0U;
    out->slot = 0U;

    task = task_create_common(attr, entry, arg, ext, name);
    if (task == NULL)
        return false;
    if (!kt_task_handle_from_task(task, out))
        kt_host_panic("task_create_handle: created task has no handle");
    return true;
}

bool kt_task_handle_enqueue(struct kt_task_handle handle)
{
    struct kt_task *task;
    uint64_t flags;

    if (!task_handle_lock(handle, &task, &flags))
        return false;
    kt_sched_enqueue(task);
    kt_spin_unlock_irqrestore(&task_pool_lock, flags);
    return true;
}

bool kt_task_handle_set_affinity(struct kt_task_handle handle, uint32_t cpu)
{
    struct kt_task *task;
    uint64_t flags;
    bool result;

    if (!task_handle_lock(handle, &task, &flags))
        return false;
    result = kt_task_set_affinity(task, cpu);
    kt_spin_unlock_irqrestore(&task_pool_lock, flags);
    return result;
}

bool kt_task_handle_set_weight(struct kt_task_handle handle, uint32_t weight)
{
    struct kt_task *task;
    uint64_t flags;
    bool result;

    if (!task_handle_lock(handle, &task, &flags))
        return false;
    result = kt_task_set_weight(task, weight);
    kt_spin_unlock_irqrestore(&task_pool_lock, flags);
    return result;
}

bool kt_task_handle_set_pi_boost(struct kt_task_handle handle, uint8_t priority)
{
    struct kt_task *task;
    uint64_t flags;

    if (!task_handle_lock(handle, &task, &flags))
        return false;
    kt_sched_set_pi_boost(task, priority);
    kt_spin_unlock_irqrestore(&task_pool_lock, flags);
    return true;
}

bool kt_task_handle_unblock(struct kt_task_handle handle)
{
    struct kt_task *task;
    uint64_t flags;
    bool result;

    if (!task_handle_lock(handle, &task, &flags))
        return false;
    result = kt_task_unblock(task);
    kt_spin_unlock_irqrestore(&task_pool_lock, flags);
    return result;
}

bool kt_task_handle_check_canary(struct kt_task_handle handle)
{
    struct kt_task *task;
    uint64_t flags;
    bool result;

    if (!task_handle_lock(handle, &task, &flags))
        return false;
    result = kt_task_check_canary(task);
    kt_spin_unlock_irqrestore(&task_pool_lock, flags);
    return result;
}

void kt_task_prepare_block(kt_list_t *wait_list, struct kt_wait_queue *wq, bool timed, uint32_t deadline)
{
    struct kt_cpu *cpu = kt_port_this_cpu();
    struct kt_task *cur = cpu->current;

    if (wait_list == NULL)
        kt_host_panic("task_prepare_block: null wait list");
    if (cur == NULL)
        kt_host_panic("task_prepare_block: no current task");
    if (cur->cpu.affinity != cpu->cpu_index)
        kt_host_panic("task_prepare_block: task %u affinity mismatch", cur->id);

    kt_spin_lock(&cpu->rq_lock);
    if (cur->state != KT_TASK_STATE_RUNNING)
        kt_host_panic("task_prepare_block: task %u is not RUNNING", cur->id);
    if (kt_list_contains(wait_list, &cur->links.wait))
        kt_host_panic("task_prepare_block: task %u already on wait list", cur->id);
    if (kt_list_contains(&cpu->sleepq, &cur->links.sleep))
        kt_host_panic("task_prepare_block: task %u already on sleep queue", cur->id);

    cur->state = KT_TASK_STATE_BLOCKED;
    cur->cpu.wake_pending = false;
    cur->wait.queue = wq;
    cur->wait.timed = timed;
    cur->wait.deadline_ticks = timed ? deadline : 0U;
    kt_list_insert_last(wait_list, &cur->links.wait);
    if (timed)
        kt_list_insert_last(&cpu->sleepq, &cur->links.sleep);
    kt_spin_unlock(&cpu->rq_lock);
}

void kt_task_block(void)
{
    struct kt_cpu *cpu;
    struct kt_task *cur;
    uint64_t flags;

    /* 与 kt_task_exit() 相同：先关中断，保证 CPU/current 快照不会跨迁移。 */
    flags = kt_port_irq_save();
    cpu = kt_port_this_cpu();
    cur = cpu->current;

    if (cur == NULL)
        kt_host_panic("task_block: no current task");
    if (cur == cpu->idle_task)
        kt_host_panic("task_block: idle task cannot block");
    if (kt_port_in_irq_context())
        kt_host_panic("task_block: called from IRQ context");
    if (cur->preempt_count != 0U)
        kt_host_panic("task_block: task %u has preempt_count=%u", cur->id, cur->preempt_count);
    if (!kt_port_irq_flags_enabled(flags))
        kt_host_panic("task_block: blocking with interrupts disabled");

    /*
     * 在到达这里之前，一次唤醒或 trap 返回可能已经将该任务调度走又调度
     * 回来；此时它是 RUNNING，已经不必再睡眠。在仍处于 on_cpu 时记录的
     * wake_pending 会由 kt_sched_schedule() 在本地 rq_lock 下处理。
     */
    if (cur->state == KT_TASK_STATE_RUNNING) {
        kt_port_irq_restore(flags);
        return;
    }
    if (cur->state != KT_TASK_STATE_BLOCKED)
        kt_host_panic("task_block: task %u is in state %u", cur->id, (uint32_t)cur->state);

    if (cur->state == KT_TASK_STATE_BLOCKED)
        kt_sched_schedule();
    else if (cur->state != KT_TASK_STATE_RUNNING)
        kt_host_panic("task_block: task %u entered state %u", cur->id, (uint32_t)cur->state);
    kt_port_irq_restore(flags);
}

bool kt_task_unblock(struct kt_task *task)
{
    if (task == NULL)
        kt_host_panic("task_unblock: null task");
    return kt_sched_unblock(task);
}

void kt_task_sleep_ticks(uint32_t ticks)
{
    struct kt_cpu *cpu;
    struct kt_task *cur;
    uint64_t flags;

    kt_task_assert_can_block("task_sleep_ticks");
    if (ticks == 0U)
        return;

    /* 进入阻塞前必须用当前 CPU 的 sleepq；关中断后再取 CPU/current。 */
    flags = kt_port_irq_save();
    cpu = kt_port_this_cpu();
    cur = cpu->current;
    kt_spin_lock(&cpu->rq_lock);
    if (cur->state != KT_TASK_STATE_RUNNING)
        kt_host_panic("task_sleep_ticks: task %u is not RUNNING", cur->id);
    if (kt_list_contains(&cpu->sleepq, &cur->links.sleep))
        kt_host_panic("task_sleep_ticks: task %u already sleeping", cur->id);

    cur->wait.queue = NULL;
    cur->wait.timed = true;
    cur->wait.deadline_ticks = kt_timer_ticks_current() + ticks;
    cur->cpu.wake_pending = false;
    cur->state = KT_TASK_STATE_BLOCKED;
    kt_list_insert_last(&cpu->sleepq, &cur->links.sleep);
    kt_spin_unlock(&cpu->rq_lock);
    kt_port_irq_restore(flags);

    kt_task_block();

    /*
     * 阻塞任务可能被 kt_task_set_affinity() 迁移，或者在唤醒时被放置到另一个
     * CPU。清理工作要在实际唤醒该任务的 CPU 上进行。
     */
    flags = kt_port_irq_save();
    cpu = kt_port_this_cpu();
    kt_spin_lock(&cpu->rq_lock);
    if (kt_list_contains(&cpu->sleepq, &cur->links.sleep))
        kt_host_panic("task_sleep_ticks: task %u left on sleep queue", cur->id);
    cur->wait.timed = false;
    cur->wait.deadline_ticks = 0U;
    kt_spin_unlock(&cpu->rq_lock);
    kt_port_irq_restore(flags);
}

void kt_task_sleep_until_ns(uint64_t deadline_ns)
{
    struct kt_cpu *cpu;
    struct kt_task *cur;
    uint64_t flags;
    uint64_t now;

    kt_task_assert_can_block("task_sleep_until_ns");
    now = kt_time_now_ns();
    if (deadline_ns <= now)
        return;

    /*
     * 精确的 hrtimer 唤醒需要 TSC-deadline one-shot 路径。在周期回退模式
     * 下，将等待时间向上取整到下一个 tick，并沿用现有的 tick 睡眠路径。
     */
    if (!kt_time_highres_available() || !kt_timer_oneshot_enabled()) {
        uint64_t ticks = (deadline_ns - now + KT_TIMER_TICK_PERIOD_NS - 1ULL) / KT_TIMER_TICK_PERIOD_NS;

        if (ticks == 0U)
            ticks = 1U;
        if (ticks > 0xFFFFFFFFULL)
            ticks = 0xFFFFFFFFULL;
        kt_task_sleep_ticks((uint32_t)ticks);
        return;
    }

    /* hrtimer 队列由时间模块拥有；先关中断再取 CPU/current。 */
    flags = kt_port_irq_save();
    cpu = kt_port_this_cpu();
    cur = cpu->current;
    kt_spin_lock(&cpu->rq_lock);
    if (cur->state != KT_TASK_STATE_RUNNING)
        kt_host_panic("task_sleep_until_ns: task %u is not RUNNING", cur->id);
    if (cur->timing.hrtimer_deadline_ns != 0U)
        kt_host_panic("task_sleep_until_ns: task %u already has a hi-res sleep", cur->id);
    if (kt_list_contains(&cpu->sleepq, &cur->links.sleep))
        kt_host_panic("task_sleep_until_ns: task %u is already on tick sleepq", cur->id);

    cur->wait.queue = NULL;
    cur->wait.timed = false;
    cur->wait.deadline_ticks = 0U;
    cur->cpu.wake_pending = false;
    cur->state = KT_TASK_STATE_BLOCKED;
    kt_hrtimer_start_locked(cpu, cur, deadline_ns);
    kt_timer_rearm_locked();
    kt_spin_unlock(&cpu->rq_lock);
    kt_port_irq_restore(flags);

    kt_task_block();

    /* 与 kt_task_sleep_ticks() 一样，在唤醒我们的 CPU 上执行清理。 */
    flags = kt_port_irq_save();
    cpu = kt_port_this_cpu();
    kt_spin_lock(&cpu->rq_lock);
    kt_hrtimer_cancel_locked(cpu, cur);
    if (cur->timing.hrtimer_deadline_ns != 0U)
        kt_host_panic("task_sleep_until_ns: task %u deadline survived", cur->id);
    kt_spin_unlock(&cpu->rq_lock);
    kt_port_irq_restore(flags);
}

void kt_task_sleep_tick(void)
{
    struct kt_cpu *cpu = kt_port_this_cpu();
    uint32_t now = kt_timer_ticks_current();
    uint64_t flags;
    kt_list_node_t *node;

    flags = kt_port_irq_save();
    kt_spin_lock(&cpu->rq_lock);
    node = kt_list_first(&cpu->sleepq);
    while (node != NULL) {
        kt_list_node_t *next = kt_list_node_next(node);
        struct kt_task *task = kt_list_node_parent(node, struct kt_task, links.sleep);

        if (task->wait.timed && kt_timer_tick_reached(now, task->wait.deadline_ticks))
            kt_sched_wake_locked(cpu, task);
        node = next;
    }
    kt_spin_unlock(&cpu->rq_lock);
    kt_port_irq_restore(flags);
}
