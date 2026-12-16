#ifndef KT_SCHED_H
#define KT_SCHED_H

#include "kt/types.h"

struct kt_task;
struct kt_cpu;

/*
 * 阶段 3 的协作式调度器，随后在阶段 5 增加了每任务 preempt_count、阶段 6
 * 增加了 BLOCKED/睡眠状态、SMP 桥接增加了每 CPU 运行队列锁/亲和性/跨 CPU
 * 唤醒、阶段 7a 增加了可替换的调度类及 fair 类（权重 + vruntime）、阶段 7c
 * 增加了 unpinned fair 任务放置/idle pull 迁移。
 *
 * 约定：
 *   - 调度器状态是每 CPU 的：current、idle_task、各调度类运行队列以及 tick
 *     超时睡眠队列都通过 kt_port_this_cpu() 读取；每个 CPU 的 rq_lock 保护其运行队列、
 *     current/idle，以及由该 CPU 负责的任务状态转换；
 *   - kt_sched_init() 要求本地中断关闭；kt_sched_schedule() 自行保存/恢复标志，并在真正
 *     进行上下文切换之前释放 rq_lock；
 *   - 每个任务都有当前的 task.cpu.affinity；新任务默认属于调用它的 CPU，
 *     kt_task_set_affinity() 可以迁移 READY 或 BLOCKED 任务；kt_sched_enqueue() 在
 *     该 CPU 的运行队列入队，并通过 reschedule IPI 唤醒空闲目标；
 *   - 每个任务都属于 `sched.class`；sched.c 按其中声明的优先级顺序选择调度类
 *     （阶段 8：RT、fair、idle），从不硬编码 fair 策略。idle 任务永远不会进入
 *     运行队列；
 *   - RUNNING 任务不在队列中；已入队任务通过 task.links.run 链接到其所属调度类
 *     的每 CPU 队列中，并设置 task.sched.on_rq；BLOCKED 任务既不在 CPU 上，也
 *     不在运行队列中；
 *   - 任务作为 current 时置位 cpu.on_cpu。若处于 BLOCKED 状态的 current 任务在
 *     真正切换离开前被唤醒，则该唤醒记录为 cpu.wake_pending，由
 *     kt_task_block()/kt_sched_schedule() 处理；
 *   - kt_sched_enqueue() 要求任务为 READY 且 !cpu.on_cpu；idle 任务永远不会入队；
 *   - kt_sched_schedule() 保存/恢复中断标志，并拒绝从 IRQ 上下文或 preempt_count
 *     != 0 的任务中调用；定时器/tick 和 reschedule IPI 路径只做事件记账，且
 *     可以设置 need_resched（tick 仅在调度类 tick 钩子要求时设置），trap 返回
 *     钩子在可抢占时消费它；
 *   - kt_preempt_enable() 可以在 preempt_count 归零后（且本地中断已使能）消费待处理的
 *     need_resched；trap 返回钩子对普通定时器 tick 执行相同处理；
 *   - 任务生命周期：任务可以在入口返回或调用 kt_task_exit()；随后变为
 *     KT_TASK_STATE_DEAD，不再入队，并且在下一个任务的 kt_sched_finish_switch()
 *     签收其换出、kt_task_exit_ready() 发布 exit.done 之前不可回收。kt_task_join()
 *     在复用固定栈/槽位前等待该事件。pinned fair 任务永不迁移。unpinned fair
 *     任务可在入队/唤醒时被放置到负载最低的 CPU，也可由 kt_task_set_affinity()
 *     迁移，或被 idle CPU 拉取。正在运行的任务永不迁移；只有 READY 或
 *     BLOCKED-off-CPU 任务可迁移。
 *   - 双 CPU 运行队列操作（亲和性迁移、unpinned 唤醒放置、idle pull）按 CPU
 *     编号升序获取 rq_lock。
 *
 * 调度器用一个已在本 CPU 上运行的任务来初始化。在 CPU0 上，该任务是启动任务
 * （使用启动栈）；在 AP 上，SMP 桥接使用 AP 栈初始化一个静态的每 AP idle
 * 任务。idle 任务永远不会入队。
 */

/*
 * 运行时每 CPU 身份绑定。宿主在 CPU bring-up 设置自己的每 CPU 寻址之前调用，
 * 并用返回值作为该 CPU 的运行时对象。模块负责维护 self/cpu_index，宿主不再
 * 直接写这两个字段。
 */
struct kt_cpu *kt_sched_cpu_bind(uint32_t cpu_index);

/* 宿主在 CPU 可参与调度时标记 online 状态；运行时不再由宿主直接写字段。 */
void kt_sched_cpu_set_online(uint32_t cpu_index, bool online);
bool kt_sched_cpu_is_online(uint32_t cpu_index);

/*
 * 初始化本 CPU 的调度器。idle_task 必须是当前正在运行的任务，必须处于
 * KT_TASK_STATE_RUNNING，且不在运行队列中。它同时成为 current 和 idle_task。
 * 运行队列与睡眠队列初始为空，CPU 的 rq_lock 也在这里初始化。
 */
void kt_sched_init(struct kt_task *idle_task);

struct kt_task *kt_sched_current(void);

/*
 * 将一个 READY、尚未入队、非 idle 的任务入队。pinned 任务进入其当前亲和 CPU；
 * unpinned fair 任务会选择负载最低的在线 CPU，并把 task.cpu.affinity 更新为该
 * CPU。该函数获取目标 rq_lock、设置 need_resched，并在目标是另一个在线 CPU
 * 时发送 reschedule IPI。调用者无论本地中断是否开启都可以调用；函数会保存/恢复中断状态。
 */
void kt_sched_enqueue(struct kt_task *task);

/*
 * 唤醒 BLOCKED 任务的底层跨 CPU 函数。pinned 任务、cpu.on_cpu 仍置位或正在换出
 * 的任务，以及本地唤醒路径，都会在当前亲和 CPU 上唤醒。unpinned 且 off-CPU 的
 * 任务会选择负载最低的 CPU，清除其活动超时（因为现在正在唤醒它），更新
 * cpu.affinity 后在该 CPU 入队。目标 rq_lock 保护睡眠队列移除、READY 状态、
 * 调度类入队和 need_resched；远端目标会收到 reschedule IPI。调用者必须已经移除
 * links.wait 并更新等待条件。永不调度。
 *
 * 返回 true 表示本次调用让一个尚未被唤醒的 BLOCKED 任务变为可运行；如果任务
 * 已经是 READY/RUNNING，或 on-CPU 任务已经带有 wake_pending，则返回 false。
 * 等待队列的 signal_one 用这个返回值跳过已超时但残留队列节点的等待者。
 */
bool kt_sched_unblock(struct kt_task *task);

/*
 * 同上，但调用者已经持有目标 CPU 的 rq_lock。返回 true 仅表示本次调用新增了
 * 一次唤醒；对已经 READY/RUNNING 或已设置 wake_pending 的任务返回 false。
 */
bool kt_sched_wake_locked(struct kt_cpu *cpu, struct kt_task *task);

/*
 * 协作式让出：将当前任务重新加入其调度类队列（idle 任务除外），按类依次询问
 * 下一个任务（idle 是最终回退），然后切换。若当前任务是唯一可运行任务，则不会
 * 发生切换。
 */
void kt_sched_yield(void);

/*
 * idle pull 入口，由 cpu_idle_loop() 在停机前调用。如果本地已排队 fair 任务，
 * 则返回 true，让 idle 循环执行调度。否则扫描在线 CPU，寻找某个至少有两个可运行
 * fair 任务的 CPU 上的 READY unpinned fair 任务，在按 CPU 编号升序持有两把
 * rq_lock 的情况下将一个任务迁移到本 idle CPU，设置本地 need_resched 并返回
 * true。正在运行的任务和 pinned 任务永不迁移。此函数自身永不调度，并要求本 CPU
 * 的调度器已初始化。
 */
bool kt_sched_balance_idle(void);

/*
 * 修改任务临时的 rt_mutex 继承优先级（0 表示清除）。有效 RT 优先级为
 * max(sched.rt_priority, pi.priority)；pi.priority 非零的 NORMAL 任务会成为
 * 有效 RT FIFO 任务。若任务处于 READY/已入队，则先出队，再按新的调度类/优先级
 * 重新入队；正在运行的任务原地修改调度类/优先级。若出现更高优先级的 READY
 * 任务，必要时会通过 reschedule IPI 唤醒目标 CPU。调用者不得持有 rq_lock
 * （rt_mutex 持有其全局 PI 锁）。
 */
void kt_sched_set_pi_boost(struct kt_task *task, uint8_t priority);

/*
 * 由上下文切换后最先运行的代码调用（新任务中的 kt_task_bootstrap，或已有任务在
 * kt_sched_schedule 中的切换后路径）。它在本 CPU 的 rq_lock 下签收前一个任务的
 * cpu.switching_out 窗口，之后 READY 迁移/idle pull 才能迁移该任务。若前一个
 * 任务是 DEAD，则接着调用 kt_task_exit_ready()，让回收者得知栈/槽位已完全离开
 * CPU。必须在关中断状态下运行。没有待签收的切换时为空操作。
 */
void kt_sched_finish_switch(void);

/*
 * 当前 CPU 的定时器 tick 记账入口。在定时器 IRQ 上下文中运行，在本 CPU 的
 * rq_lock 下调用当前任务的 sched.class->tick 钩子（fair 推进
 * sched.vruntime/sched.runtime_ticks；RR 消耗 sched.rt_slice），且永不调度。
 * 返回 true 表示本次 tick 应请求重调度；FIFO RT 的 tick 返回 false。
 */
bool kt_sched_tick(void);

/*
 * 调度侧的 tick 事件：处理到期的 tick 睡眠任务，再调用 kt_sched_tick()；
 * 需要时请求重调度。由时间模块在真实 tick 增加时间 tick 计数后调用，
 * 永不调度。
 */
void kt_sched_tick_event(void);

/*
 * 宿主事件：为当前 CPU 请求一次重调度。可在 IRQ 上下文调用；只做事件记账，
 * 不调度。
 */
void kt_sched_request_resched(void);

/* 查询当前 CPU 是否有待处理的重调度请求；供宿主 trap 返回等路径使用。 */
bool kt_sched_need_resched(void);

/*
 * 当前 CPU 的核心调度入口。可以在本地中断关闭或开启时调用；它保存标志，获取本 CPU
 * 的 rq_lock 做决策，在 kt_task_switch_raw() 之前释放该锁，然后在当前任务恢复时
 * 清除 need_resched 并恢复标志。不得从 IRQ 上下文调用，也不得在
 * current->preempt_count != 0 时调用。当前任务可能处于 RUNNING（正常让出/抢占）、
 * BLOCKED（kt_task_block()）或 DEAD（kt_task_exit()）；RUNNING 的非 idle 任务会重新
 * 入队，BLOCKED 任务保持睡眠，除非 cpu.wake_pending 记录了与切换竞争的唤醒。
 * DEAD 任务永不重新入队，其换出由下一个任务签收。从运行队列选中的任务会在同一把
 * rq_lock 下发布 RUNNING 和 cpu.on_cpu，之后才释放锁。
 */
void kt_sched_schedule(void);

#endif /* KT_SCHED_H */
