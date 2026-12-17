#ifndef KT_TASK_H
#define KT_TASK_H

#include "kt/list.h"
#include "kt/sched_prio.h"
#include "kt/task_ext.h"
#include "kt/types.h"

/*
 * 内核任务与上下文切换原语。
 *
 * 阶段 2 引入了静态任务池/栈池和手工双任务切换。阶段 3 增加了每 CPU 运行
 * 队列和协作式调度器（见 kt/sched.h）；kt_task_switch_raw() 是调度器的底层切换
 * 函数，而 kt_task_switch() 仍是阶段 2 自测使用的带状态检查的手工辅助函数。
 *
 * 阶段 4 增加了定时器抢占；阶段 5 增加了每任务的 preempt_count（见
 * preempt.h/spinlock.h）；阶段 6 增加了 BLOCKED 任务、等待节点和睡眠超时
 * 状态；阶段 7a 增加了调度类指针、fair 权重/vruntime 记账、每任务运行 tick
 * 数，以及 READY/BLOCKED 状态下对 kt_task_set_affinity() 的支持。阶段 7c
 * 增加了 pinned/unpinned 任务迁移和 KT_CPU_AFFINITY_ANY。任务拥有一个内核栈
 * 和一个保存的栈指针。可变状态分组在 cpu/sched/pi/wait/timing/links/exit
 * 子结构中；上下文切换用的栈指针和身份字段仍留在顶层。任务生命周期新增
 * KT_TASK_STATE_DEAD：kt_task_exit() 切换离开，kt_task_join() 则等待换出签收后
 * 再复用固定的栈/槽位。任务入口可以返回；此时 kt_task_bootstrap() 会以状态 0
 * 退出。
 * 机器上下文的保存/恢复由架构端口完成：切换时必须关闭本地中断，端口负责
 * 保存/恢复其架构需要的寄存器（参考 x86_64 port 使用 task.sp 保存 RSP）。
 * 新任务的初始上下文由 kt_port_task_init_context() 准备，首次运行进入
 * kt_task_bootstrap()。中断使能、FPU/SIMD、FS/GS 和其他架构状态由端口/宿主
 * 管理；共享调度器不假定它们的布局。
 *
 * 任务的执行域由 task->ext 描述（见 task_ext.h）：调度类和策略与执行域
 * 相互独立。当前所有普通 kernel thread、boot 和 AP idle 任务都带显式的
 * kernel-thread 扩展；user thread/vCPU 的执行域结构已预留，尚未创建。
 */
struct kt_wait_queue;
struct kt_sched_class;
struct kt_rt_mutex;
struct kt_task_ext;

/*
 * kt_task_set_affinity() 接受的“任意 CPU”/未绑定哨兵值。任务的 cpu.affinity
 * 字段永远不会存储该值：该字段始终是任务当前排队、运行或阻塞所在的 CPU，
 * 而 cpu.pinned 表示调度器是否可以迁移该任务。
 */
#define KT_CPU_AFFINITY_ANY ((uint32_t)0xFFFFFFFFU)

enum kt_task_state {
    KT_TASK_STATE_NEW = 0, /* 任务存储池中的空闲槽位 / 尚未启动的任务 */
    KT_TASK_STATE_READY,   /* 可运行；通常位于所属 CPU 的运行队列中 */
    KT_TASK_STATE_RUNNING, /* 当前正在其亲和 CPU 上运行 */
    KT_TASK_STATE_BLOCKED, /* 睡眠中；不在 CPU 上，也不在运行队列中 */
    KT_TASK_STATE_DEAD     /* 已退出的僵尸任务；等待 kt_task_join() 回收 */
};

/* CPU 放置与上下文切换握手状态。 */
struct kt_task_cpu_state {
    uint32_t affinity;       /* 当前 CPU；绝不会是 KT_CPU_AFFINITY_ANY */
    bool pinned;             /* false：fair 放置逻辑可以迁移该任务 */
    bool on_cpu;             /* 当前是亲和 CPU 的 current 任务 */
    bool wake_pending;       /* 在仍处于 BLOCKED 且 on_cpu 时被唤醒 */
    bool switching_out;      /* 换出尚未签收 */
};

/* 调度类归属以及 fair/RT 记账。 */
struct kt_task_sched_state {
    const struct kt_sched_class *class; /* RT/fair/idle 策略对象 */
    uint32_t weight;         /* fair 类的相对权重 */
    uint64_t vruntime;       /* fair 类的虚拟运行时间 */
    uint64_t runtime_ticks;  /* 运行时累计的 tick 数，供统计使用 */
    uint8_t policy;          /* NORMAL/FIFO/RR 基础策略 */
    uint8_t rt_priority;     /* RT 基础优先级 1..99（NORMAL 为 0） */
    uint8_t rt_slice;        /* RR 剩余 tick 数 */
    bool on_rq;              /* 已链接到其 cpu.affinity 对应 CPU 的类队列中 */
    bool yield_requested;    /* kt_sched_yield 要求重新排到队尾 */
    bool rt_requeue_head;    /* 内部使用：当前 RT 任务重新插回队首 */
};

/* rt_mutex 所有权/阻塞关系图。 */
struct kt_task_pi_state {
    struct kt_rt_mutex *blocked_on; /* 该任务正在等待的 mutex，若存在 */
    kt_list_t held_locks;           /* 该任务持有的 rt_mutex.held_node 链表 */
    uint8_t priority;            /* 临时继承的 RT 优先级 0..99 */
    uint8_t waiter_prio;         /* 等待 rt_mutex 期间公布的优先级 */
    uint32_t waiting;            /* blocked_on!=NULL 的原子镜像 */
};

/* 通用等待/睡眠状态。 */
struct kt_task_wait_state {
    struct kt_wait_queue *queue;    /* 所属等待队列，或 NULL */
    uint32_t deadline_ticks;     /* 带超时时的绝对 tick 截止时间 */
    bool timed;                  /* 超时正在生效 */
};

/* 高精度睡眠截止时间和延迟观测时间戳。 */
struct kt_task_timing_state {
    uint64_t wake_ns;             /* 用于观测的唤醒时间戳 */
    uint64_t hrtimer_deadline_ns; /* 绝对高精度截止时间；0 = 无 */
    uint64_t timer_irq_latency_ns; /* 截止时间 -> 定时器 ISR 延迟 */
};

/* 队列成员关系链接。根据当前阻塞状态，任务的 run/wait/sleep/hrtimer 链接
 * 可能已链接或未链接；切换和等待队列协议决定哪些链接集合有效。 */
struct kt_task_link_state {
    kt_list_node_t run;       /* 调度类运行队列 */
    kt_list_node_t sleep;     /* CPU 睡眠队列（tick 超时） */
    kt_list_node_t wait;      /* 等待队列 / mutex / rt_mutex 等待链表 */
    kt_list_node_t hrtimer;   /* CPU hrtimer 队列（高精度睡眠） */
};

/*
 * 退出/回收握手。kt_task_exit() 先发布 exit.status，再标记任务为 DEAD。
 * 只有 kt_sched_finish_switch() 签收换出之后（即任务确实已离开自身栈之后），
 * exit.done 才会置位；回收者在复用槽位前会等待这一事件。exit.claimed 归
 * 单个回收者所有，并由任务池锁保护。
 */
struct kt_task_exit_state {
    int status;             /* 传给 kt_task_exit() 的退出码 */
    bool done;              /* 换出已签收；槽位已完全离开 CPU */
    bool claimed;           /* 回收者在完成回收前独占该僵尸任务 */
};

struct kt_task {
    uint64_t sp;             /* 端口保存的任务上下文/栈指针 */
    uintptr_t stack_low;     /* 最低地址，存放栈 canary */
    uintptr_t stack_high;    /* 栈最高字节的下一地址 */
    enum kt_task_state state;
    uint32_t preempt_count;  /* 大于 0 时禁止被动抢占；每任务一份 */

    struct kt_task_cpu_state cpu;
    struct kt_task_sched_state sched;
    struct kt_task_pi_state pi;
    struct kt_task_wait_state wait;
    struct kt_task_timing_state timing;
    struct kt_task_link_state links;
    struct kt_task_exit_state exit;

    /* 身份与入口元数据。 */
    void (*entry)(void *);   /* 任务入口；返回时以状态 0 退出 */
    void *arg;
    uint32_t id;
    uint64_t generation;        /* 槽位每次分配递增；任务句柄的一部分 */
    const char *name;
    struct kt_task_ext *ext;    /* 执行域扩展；必须在入队前完成初始化 */
};

/*
 * 任务句柄：任务池槽位号 + 该槽位当前任务实例的 generation。
 *
 * 槽位在 join 后可能被新的 kt_task_create*() 复用；每次 slot 分配任务时
 * generation 递增。旧句柄因此会在槽位复用后失配，句柄 API 返回 false，而不是
 * 作用到新任务。slot 越界或 generation==0 的句柄无效。
 *
 * 句柄不是引用计数：持有句柄不阻止任务退出或被回收；join 成功后句柄失效。
 * boot 和 AP idle 任务不在普通任务池中，不能用这个句柄表示。
 */
struct kt_task_handle {
    uint64_t generation;
    uint32_t slot;
};

/* 调度器和 rt_mutex 使用的有效 RT 判定。 */
static inline bool kt_task_sched_is_rt(const struct kt_task *task)
{
    return task != NULL &&
           (task->sched.policy != KT_TASK_SCHED_NORMAL ||
            task->pi.priority != 0U);
}

static inline uint8_t kt_task_effective_rt_prio_with_pi(const struct kt_task *task,
                                                    uint8_t pi_priority)
{
    uint8_t prio = 0U;

    if (task == NULL)
        return 0U;
    if (task->sched.policy != KT_TASK_SCHED_NORMAL) {
        prio = task->sched.rt_priority;
        if (prio < KT_SCHED_RT_PRIO_MIN)
            prio = KT_SCHED_RT_PRIO_MIN;
        if (prio > KT_SCHED_RT_PRIO_MAX)
            prio = KT_SCHED_RT_PRIO_MAX;
    }
    if (pi_priority > prio)
        prio = pi_priority;
    return prio;
}

static inline uint8_t kt_task_effective_rt_prio(const struct kt_task *task)
{
    return kt_task_effective_rt_prio_with_pi(
        task, task != NULL ? task->pi.priority : 0U);
}

/*
 * 基础策略为 RR 的任务仍保持轮转，除非优先级继承确实将其有效优先级提升到
 * 基础优先级之上。带有 pi 提升的 NORMAL 任务属于有效 RT，按 FIFO 行为运行；
 * 基础策略为 FIFO 的任务始终是 FIFO。
 */
static inline bool kt_task_rt_is_rr_effective(const struct kt_task *task)
{
    return task != NULL && task->sched.policy == KT_TASK_SCHED_RR &&
           task->pi.priority <= task->sched.rt_priority;
}

/*
 * CPU0 的启动上下文。阶段 2 将其作为从启动栈切换离开的任务；阶段 3 将其
 * 设为 CPU0 的每 CPU idle 任务（current 和 idle_task 指针）。其
 * stack_low/stack_high 为启动栈边界。
 */
extern struct kt_task kt_task_boot;

/*
 * 初始化启动/idle 任务描述符。必须在 kt_sched_init(&kt_task_boot) 或任何使用
 * kt_task_boot 的手工 kt_task_switch() 之前调用。
 */
void kt_task_init_boot(void);

/*
 * 可选的普通任务存储池。
 *
 * 默认存储是模块内部的静态数组（KT_CONFIG_MAX_TASKS 个任务槽和
 * KT_CONFIG_TASK_STACK_SIZE 字节栈）。宿主如果想使用自己管理的内存，必须
 * 在每 CPU 存储已绑定之后、kt_task_init_boot() 之前调用
 * kt_task_storage_configure()，提供三个连续数组：
 *   - tasks：task_count 个 struct kt_task；
 *   - kthread_exts：task_count 个 struct kt_kthread_ext；
 *   - stacks：task_count * stack_size 字节内核栈。
 *
 * tasks 按 struct kt_task 对齐，kthread_exts 按 struct kt_kthread_ext 对齐，
 * stacks 必须 16 字节对齐，stack_size 必须是 16 的倍数。模块不会分配或释放
 * 这些内存，宿主要保证它们在运行时一直有效。boot 任务和 AP idle 任务不占用
 * 这个池。配置成功返回 true；传入非法参数、或运行时已经通过
 * kt_task_init_boot()/任务创建开始使用存储时返回 false。
 */
struct kt_task_storage {
    struct kt_task *tasks;
    struct kt_kthread_ext *kthread_exts;
    uint8_t *stacks;
    uint32_t task_count;
    uint32_t stack_size;
};

bool kt_task_storage_configure(const struct kt_task_storage *storage);

/*
 * 创建 kernel-thread 域任务时的调度属性。调度策略与执行域分离：调用者通过
 * struct kt_task_attr 选择 fair（KT_TASK_SCHED_NORMAL，rt_priority 必须为 0）或 RT FIFO/RR
 * （rt_priority 为 1..99，且当前内核要求 pinned=true）。
 *
 * cpu 是初始亲和 CPU；pinned=false 只允许用于 fair 任务，调度器可以在入队/
 * 唤醒放置时迁移它。cpu 的具体放置与 kt_task_create_on()/kt_task_create_unpinned()
 * 的既有语义相同。
 */
struct kt_task_attr {
    uint32_t cpu;
    bool pinned;
    enum kt_task_sched_policy policy;
    uint8_t rt_priority;
};

/*
 * 使用显式调度属性创建一个 kernel-thread 域任务。扩展初始化在任务入队前
 * 完成；当前只提供 KTHREAD 域的默认扩展初始化，其他执行域通过
 * kt_task_create_with_ext() 挂接。返回值与失败语义同 kt_task_create_on()。
 */
struct kt_task *kt_task_create_kthread(void (*entry)(void *), void *arg,
                                 const struct kt_task_attr *attr,
                                 const char *name);

/*
 * 使用调用方提供的执行域扩展创建任务。ext 必须由对应的执行域初始化，且
 * ext->ops 非空；模块不会复制或释放 ext 存储，ext 必须一直有效到任务被
 * kt_task_join() 回收。回收时模块在任务池锁之外调用 ext->ops->release()。
 * 普通 kernel-thread 任务继续使用 kt_task_create_kthread()；用户线程/vCPU
 * 等执行域应通过这个入口把自己的扩展挂到任务上。
 */
struct kt_task *kt_task_create_with_ext(void (*entry)(void *), void *arg,
                                 const struct kt_task_attr *attr,
                                 struct kt_task_ext *ext,
                                 const char *name);

/*
 * 从任务存储池创建任务并准备其初始栈帧。池耗尽时返回 NULL；entry 为 NULL
 * 属于编程错误，会触发 panic。新任务以 KT_TASK_STATE_READY 启动，links.run
 * 未链接；调度器必须先将其入队，它才能运行。池的分配/回收由全局锁串行化；
 * 仍被未回收 DEAD 任务占用的槽位不会分配给分配器。
 */
struct kt_task *kt_task_create(void (*entry)(void *), void *arg, const char *name);

/*
 * 创建绑定到 cpu 的任务。任务最终入队时，该 CPU 必须在线并且已有调度器；
 * 创建本身只初始化描述符。kt_task_create() 会绑定到调用它的 CPU。
 * kt_task_create_unpinned() 创建一个 fair 任务，调度器可以通过唤醒放置/idle
 * pull 迁移它。对未绑定任务来说，入队时仍会为其选择初始 CPU。
 */
struct kt_task *kt_task_create_on(uint32_t cpu, void (*entry)(void *), void *arg,
                            const char *name);
struct kt_task *kt_task_create_unpinned(void (*entry)(void *), void *arg,
                                  const char *name);

/*
 * 创建基础策略为 KT_TASK_SCHED_FIFO 或 KT_TASK_SCHED_RR、优先级为 1..99 的绑定
 * RT 任务。RT 任务刻意创建为绑定状态：阶段 8 不实现 RT 负载均衡。调度器采用
 * 的有效调度类由 kt_task_sched_is_rt()/kt_task_effective_rt_prio() 决定。
 */
struct kt_task *kt_task_create_rt_on(uint32_t cpu, enum kt_task_sched_policy policy,
                               uint8_t priority, void (*entry)(void *),
                               void *arg, const char *name);
struct kt_task *kt_task_create_rt(enum kt_task_sched_policy policy, uint8_t priority,
                            void (*entry)(void *), void *arg,
                            const char *name);

/*
 * 任务句柄 API。
 *
 * 普通 kt_task_create*() 返回的裸指针只适合“调用者确实仍持有这个活动任务”的
 * 短期使用；一旦 join 成功回收，槽位可能被复用，旧裸指针无法与新任务区分。
 * 跨越任务生命周期保存的引用应使用句柄（或者由宿主另行维护 pid/generation）。
 * 句柄 API 对失效句柄返回 false；它们不会改变底层裸指针 API 的调用前提。
 */
/*
 * 将调用者仍持有活动引用的 task 转为句柄。这不是“校验旧指针”的接口：如果
 * task 指针已经因槽位复用而指向新任务，它会把新任务包装成一个合法句柄。调用
 * 者必须保证这是当前有效的任务引用（典型用法：紧接着创建调用转换，或由确定
 * 仍拥有该任务的层调用）。长期引用应直接保存 kt_task_handle。
 */
bool kt_task_handle_from_task(struct kt_task *task, struct kt_task_handle *out);
bool kt_task_handle_from_current(struct kt_task_handle *out);
bool kt_task_handle_is_valid(struct kt_task_handle handle);

/*
 * 用与 kt_task_create_with_ext() 相同的属性/扩展参数创建任务（ext 可以为 NULL，
 * 表示默认 kernel-thread 扩展），但不自动入队。成功时 *out 是稳定句柄。
 * 失败（池耗尽）时 *out 被置为无效句柄并返回 false。
 */
bool kt_task_create_handle(const struct kt_task_attr *attr,
                           void (*entry)(void *), void *arg,
                           struct kt_task_ext *ext, const char *name,
                           struct kt_task_handle *out);

/*
 * 句柄版任务操作；句柄失效（任务已回收或槽位被复用）时返回 false。
 * join 与 enqueue 等仍要求调用者满足对应的原 API 状态/上下文前提。
 */
bool kt_task_handle_join(struct kt_task_handle handle, int *status);
bool kt_task_handle_enqueue(struct kt_task_handle handle);
bool kt_task_handle_set_affinity(struct kt_task_handle handle, uint32_t cpu);
bool kt_task_handle_set_weight(struct kt_task_handle handle, uint32_t weight);
bool kt_task_handle_set_pi_boost(struct kt_task_handle handle, uint8_t priority);
bool kt_task_handle_unblock(struct kt_task_handle handle);
bool kt_task_handle_check_canary(struct kt_task_handle handle);

/*
 * 初始化 AP（cpu >= 1）使用的静态 idle 任务。AP 在 kt_sched_init() 之前调用此
 * 函数；该 idle 任务使用传入的 AP 栈边界，且永远不会进入运行队列。CPU0 使用
 * kt_task_boot。
 */
struct kt_task *kt_task_init_ap_idle(uint32_t cpu, uintptr_t stack_low,
                               uintptr_t stack_high);

/*
 * 以指定退出状态终止当前任务。永不返回。任务以 KT_TASK_STATE_DEAD 状态切换离开，
 * 并保持僵尸状态，直到 kt_task_join() 回收其槽位。从任务入口返回等价于
 * kt_task_exit(0)。
 *
 * 调用者必须是普通、非 idle 的 RUNNING 任务，且本地中断已使能、preempt_count == 0。
 * 它必须已经释放普通 mutex 和等待对象；上下文检查会识别自旋锁/irqsave 区段，
 * 仍持有的 rt_mutex 会被拒绝。不会自动释放任何仍持有的锁。
 *
 * 在发布 DEAD 状态之前，会调用 task->ext->ops->detach()（若存在），用于从
 * owner 列表摘除任务；该回调不能阻塞，也不能释放 ext。
 */
KT_NORETURN void kt_task_exit(int status);

/*
 * 等待任务退出并回收其槽位。目标必须是任务存储池中的活动任务
 * （READY/RUNNING/BLOCKED）或僵尸任务，且不能是调用者自身或 idle 任务。
 * 调用者必须是普通的 RUNNING 任务（任务上下文）；等待期间会无超时地阻塞。
 *
 * 同一目标只能由一个回收者认领。成功时，若 *status 非 NULL 则写入退出状态，
 * 并将槽位恢复为 KT_TASK_STATE_NEW；本次调用之后该指针失效，直到后续
 * kt_task_create() 返回同一槽位。目标无效、空闲或已被认领时返回 false。任务
 * 退出时若没有回收者，会保持 DEAD 僵尸状态，其槽位不会被复用。
 *
 * 在归还槽位之前，回收者会在不持有 task_pool_lock 的上下文中调用
 * task->ext->ops->release()（若存在）。release 完成后槽位才会被复用。
 *
 * 重要限制：这是裸指针 API。任务池槽位可能被复用，裸指针本身不携带
 * generation；join 成功后再次使用旧指针，或把它长期保存在进程表中，可能命中
 * 复用该槽位的新任务，误认领甚至提前回收新任务。需要跨任务生命周期保存引用时
 * 请使用 kt_task_handle_* API（或宿主自行维护 pid/generation）。调用者必须在
 * 裸指针 join 成功后彻底丢弃该指针，不能依赖“旧指针返回 false”的保证。
 */
bool kt_task_join(struct kt_task *task, int *status);

/*
 * 下一个任务签收 DEAD 任务的换出后，由调度器调用的回调。在 join 等待队列锁
 * 下置位 task.exit.done 并唤醒回收者。在该任务真正离开 CPU 之前，调用者不得
 * 调用此函数（签收点是 kt_sched_finish_switch()）。
 */
void kt_task_exit_ready(struct kt_task *task);

/*
 * 修改 fair 任务的 CPU 亲和性/绑定策略。
 *
 * cpu 是具体的 CPU ID 或 KT_CPU_AFFINITY_ANY：
 *   - KT_CPU_AFFINITY_ANY 解除任务绑定。对 RUNNING/on_cpu 任务也允许使用，因为
 *     此时不会立即迁移；若任务处于 READY 且已入队，会通知 idle CPU 来拉取。
 *     后续的唤醒/idle pull 可以迁移该任务。
 *   - 具体 CPU 会将任务绑定到该 CPU。对 RUNNING/on_cpu 任务，允许重新绑定到
 *     其当前 CPU，但不允许迁移到其他 CPU。
 *   - READY 且已入队：按 CPU 编号升序获取两把 rq_lock，从源调度类队列出队，
 *     再入队到目标 CPU；
 *   - READY 且未入队：更新亲和性，后续入队使用目标 CPU；
 *   - BLOCKED 且 off-CPU：更新亲和性，把其活动超时从源 CPU sleepq 移到目标
 *     CPU，并将绝对截止时间重基到目标 CPU 的 tick 域；后续唤醒在目标 CPU 上
 *     进行。
 * idle 任务、NEW/DEAD 任务、无效 CPU ID、离线 CPU 以及尚未初始化调度器的 CPU
 * 均返回 false。若 READY/BLOCKED 任务的上下文切换尚未签收
 * （task.cpu.switching_out），也会返回 false，而不会与切换竞争；该窗口很短，
 * 调用者可在任务完全离开 CPU 后重试。调用者不得持有 rq_lock。此函数是绑定
 * 策略/READY/BLOCKED 迁移辅助函数；把当前正在运行的任务迁移到其他 CPU 仍需
 * 停止/远端协调，因此这里刻意不支持。
 */
bool kt_task_set_affinity(struct kt_task *task, uint32_t cpu);

/*
 * 设置 fair 任务的相对权重（KT_SCHED_WEIGHT_MIN..KT_SCHED_WEIGHT_MAX）。权重只影响
 * 后续的 tick 记账；任务不会重新入队。任务不属于 fair 类、处于 NEW/DEAD 状态，
 * 或目标 CPU 离线/未初始化时返回 false。调用者不得持有 rq_lock。无效权重值会
 * 触发 panic。
 */
bool kt_task_set_weight(struct kt_task *task, uint32_t weight);

/*
 * 调度器使用的底层上下文切换。
 *
 * 调用者负责维护任务状态和运行队列成员关系；此函数只检查指针/中断前置条件，
 * 并通过 kt_port_context_switch() 切换机器上下文。当另一个任务切换回 prev 时，
 * 该函数才会返回。
 */
void kt_task_switch_raw(struct kt_task *prev, struct kt_task *next);

/*
 * 从 prev 切换到 next 的手工、带状态检查的上下文切换。
 *
 * 约定：
 *   - 必须关闭本地中断；
 *   - prev 必须是 KT_TASK_STATE_RUNNING，next 必须是 KT_TASK_STATE_READY；
 *   - 只有另一个任务切换回 prev 后，此调用才返回。
 *
 * 阶段 3 的调度器改用 kt_task_switch_raw()。
 */
void kt_task_switch(struct kt_task *prev, struct kt_task *next);

/* 当 stack_low 处的 64 位栈 canary 完好时返回 true。 */
bool kt_task_check_canary(const struct kt_task *task);

/*
 * 阶段 6 的阻塞与睡眠约定。
 *
 * 除非当前上下文是普通的 RUNNING 任务、不在 IRQ 上下文、preempt_count == 0
 * 且本地中断已使能，否则 kt_task_assert_can_block() 会触发 panic。阻塞原语必须在入口
 * 调用它。
 */
void kt_task_assert_can_block(const char *who);

/*
 * 在调用者持有等待队列/mutex 条件锁的情况下，把当前任务准备为阻塞状态。
 * wait_list 是调用者的等待者链表（任务 links.wait）；wq 是通用等待所属的
 * wait_queue，mutex 等待传入 NULL。此函数设置 state=BLOCKED，记录可选的超时
 * 数据，并在带超时时把任务加入本地 CPU 的睡眠队列；调用者随后释放条件锁，
 * 再调用 kt_task_block()。加锁顺序为 condition-lock -> 本地 rq_lock。
 */
void kt_task_prepare_block(kt_list_t *wait_list, struct kt_wait_queue *wq, bool timed,
                        uint32_t deadline);

/*
 * 把当前任务调度走。调用者必须已在等待队列/mutex 锁下完成准备：
 * state == KT_TASK_STATE_BLOCKED，且 links.wait 已插入（如有）。此函数只在该锁
 * 释放后执行调度步骤。任务被唤醒时返回。若任务在本次调用前已被调度/唤醒，
 * 则直接返回而不睡眠。任务仍处于 on_cpu 时记录的唤醒会存入 cpu.wake_pending，
 * 由调度器处理。
 */
void kt_task_block(void);

/*
 * 唤醒 BLOCKED 任务的底层函数。调用者必须已经从队列中移除其 links.wait（如有），
 * 并更新受保护的等待条件。可在任务上下文和 IRQ 上下文中安全调用；永不调度。
 * 若任务的 cpu.on_cpu 仍置位，则记录 cpu.wake_pending，由该任务自身的
 * kt_task_block/调度器路径处理，避免重复加入运行队列。
 *
 * 返回 true 表示目标在本调用中从尚未唤醒变为可运行；目标已经 READY/RUNNING，
 * 或 on-CPU 目标已经带有 wake_pending 时返回 false。等待队列的 signal_one
 * 用它跳过已经超时但节点尚未清理的等待者。
 */
bool kt_task_unblock(struct kt_task *task);

/*
 * 让当前任务至少睡眠 ticks 个定时器 tick。ticks == 0 时立即返回。被唤醒的任务
 * 会正常返回；需要知道唤醒原因时，调用者应使用等待队列并重新检查条件。
 * ticks 必须小于 2^31（kt_timer_tick_reached() 的半区间限制）；更大值不在契约内。
 */
void kt_task_sleep_ticks(uint32_t ticks);

/*
 * 高精度绝对睡眠。阻塞直到 kt_time_now_ns() 达到 deadline_ns（必须使用已标定的
 * TSC/时间基准；one-shot 定时器不可用时回退到 tick 睡眠）。需要精确定时器 IRQ
 * 延迟的调用者可在返回后检查 task.timing.timer_irq_latency_ns。任务在带有
 * 活动 hrtimer 截止时间的 BLOCKED 状态下不会被迁移；截止时间保存在当前 CPU 的
 * hrtimer 队列中。
 */
void kt_task_sleep_until_ns(uint64_t deadline_ns);

/* 每个 CPU 在每个定时器 tick 调用一次，用于处理该 CPU 睡眠队列中到期的超时。 */
void kt_task_sleep_tick(void);

#endif /* KT_TASK_H */
