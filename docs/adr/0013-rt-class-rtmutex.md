# ADR 0013: 阶段 8 RT 调度类与 rt_mutex 优先级继承

- 日期：2026-12-15
- 状态：接受
- 范围：阶段 8 的 RT 调度类（优先级 1..99、FIFO/RR）、RT 唤醒抢占、
  `rt_mutex` 的 owner/waiter 优先级继承与 PI 链
- 前提：`phase8a-complete`（TSC 高精度时间基准、LAPIC TSC-deadline、
  hrtimer、R0 级观测与 fair 1ms 基线）

## 背景

阶段 7 只有 fair 与 idle 两个调度类；任务没有 RT 优先级，tick 只在
fair 上推进 vruntime，timer ISR 对所有当前任务都会设置
`need_resched`。阶段 8a 已提供高精度时钟、hrtimer 和观测路径，现在需要
把“谁必须先运行”和“优先级反转时谁被临时提升”的语义放进来：

- RT class 必须排在 fair 之前；
- 优先级 1..99，数值越大优先级越高；
- FIFO 不允许被 tick 轮转，RR 只在时间片耗尽时轮转；
- 一个更高优先级 RT 任务就绪时，应在可抢占点立刻打断 fair/较低 RT；
- 普通 mutex 仍不提供 PI，`rt_mutex` 必须把高优先级等待者沿 owner 链
  传递，但不能覆盖任务的基础 policy/priority。

## 决策

1. **任务的有效 RT 属性**
   - `struct task` 增加 `sched_policy`（NORMAL/FIFO/RR）、基础
     `rt_priority`（1..99）、临时 `pi_priority`（0..99）、RR 剩余
     `rt_slice` 和 RT 队列链接信息。
   - `task_sched_is_rt(t)` = 基础 policy 为 FIFO/RR **或** 当前有
     `pi_priority != 0`。`task_effective_rt_prio(t)` =
     `max(base rt_priority, pi_priority)`。
   - NORMAL 任务被继承优先级时临时成为有效 RT FIFO 任务；基础
     `sched_policy/rt_priority` 不变。基础 RR 任务只有在继承优先级
     **高于** 自身基础优先级时才按 FIFO 处理；继承值低于/等于基础值时
     仍为 RR。
   - `task_create_rt_on(cpu, policy, prio, ...)` 创建 pinned RT 任务；
     `task_create_rt()` 绑定当前 CPU。阶段 8 不做 RT 负载均衡，因此
     effective-RT 任务及正在 `rt_mutex` 中等待的任务拒绝
     `task_set_affinity()`（避免 PI 图和等待节点在迁移中失去同步）。
   - 自动放置路径（`sched_enqueue`/`sched_unblock`/idle pull）不对
     effective-RT 任务做跨 CPU 负载均衡；它们留在亲和 CPU 上。

2. **RT 调度类与队列**
   - 每 CPU 有 `SCHED_RT_PRIO_LEVELS`（100）个 per-priority FIFO 队列和
     两个 64-bit bitmap（0 级保留不用）；`pick_next()` 从最高非空
     优先级取队首，O(1) 级选择。
   - 类顺序为 `RT > fair > idle`；无 RT 任务时 fair 仍按 vruntime，
     idle 最后兜底。
   - 当前 RUNNING 的 RT 任务在 `sched_schedule()` 中重新入队：
     - 被更高 RT 抢占，或发生了无关 need/fair 唤醒但当前仍是最高可运行 RT 时，
       FIFO 以及“尚未耗尽时间片”的 RR 任务插回本优先级**队首**，保证更高
       任务阻塞/退出后能接续，且同优先级不因一次无关的 `need_resched` 被
       轮转；
     - `rt_slice` 耗尽的 RR、显式 `sched_yield()` 的 FIFO/RR 任务插到
       **队尾**。
     - `sched_yield()` 在本地关中断下设置 `yield_requested`，由
       `sched_schedule()` 消费并清除；RT 的队首/队尾标志由
       `rt_requeue_head` 传给 RT class。
   - RR 时间片 `SCHED_RR_QUANTUM_TICKS = 10`；在 1 kHz tick 下为 10 ms。
     没有 RT throttling、没有 DEADLINE、没有 RT 优先级组/带宽限制。

3. **tick 语义：由类决定是否要求调度**
   - `struct sched_class.tick` 由 `void` 改为返回 `bool`；
     `sched_tick()` 返回该值；timer ISR 只在返回 true 时设置
     `need_resched`（其他唤醒路径仍可独立设置）。
   - fair 与 idle 的 tick 仍返回 true，保持阶段 7 的“tick 是 fair 抢占点”
     语义。
   - RT FIFO 返回 false；RT RR 只在 `rt_slice` 减到 0 时返回 true。
     因此 FIFO 当前任务不会被 tick 抢占；被更高 RT 唤醒时由唤醒路径
     设置 need/发送 IPI，而不是靠 tick。
   - timer 仍是 1 kHz tick + hrtimer 的 one-shot 组合；ISR 仍不调度，
     trap 返回路径才切换。阶段 8a 的 tick 记账、hrtimer 到期、high-res
     sleep 和观测计数不变。

4. **唤醒抢占**
   - 新增本地判定：若目标 CPU 当前是 idle，任何 READY 任务都可抢占；
     若唤醒/入队的任务是 effective-RT，则当前不是 RT 或任务优先级更高
     时立即要求调度；同优先级 RT 不抢占。
   - 本地需要立即检查时，通过 LAPIC self-IPI（reschedule vector）在
     可抢占点触发 trap-return 调度；远端唤醒沿用已有的 reschedule IPI。
   - 该路径用于 `sched_enqueue()`、`sched_unblock()`（wait queue/mutex/
     rt_mutex 唤醒）和 `sched_set_pi_boost()`（继承提升/下降）。
   - 没有实现“任意内核路径立即 schedule”：仍遵守“ISR 不调度、spinlock/
     关中断边界不调度、trap 返回或 task context 调度点才切换”的契约。

5. **rt_mutex 与优先级继承**
   - `include/rt_mutex.h`/`kernel/rt_mutex.c` 实现一个 sleeping PI mutex；
     所有 PI 元数据由全局 `rt_mutex_pi_lock` 保护。锁顺序固定为
     `rt_mutex_pi_lock -> rq_lock`，调度器不获取 PI 锁。
   - mutex 保存 owner、按 `pi_waiter_prio` 降序（同优先级 FIFO）排列的
     waiters，以及锁在 owner 的 `held_rt_mutexes` 中的 `held_node`。
   - `rt_mutex_lock()` 在 free 时直接取锁；否则把当前任务放入 waiter
     表，按 `task_effective_rt_prio()` 排序，并在本地 rq_lock 下发布
     BLOCKED，然后调用 `task_block()`。mutex 的等待者复用
     `task.links.wait`，任务同时只能等待一个 rt_mutex。
   - 新等待者阻塞后调用 PI 传播：owner 的 `pi_priority` 取所有持有锁
     的最高等待者优先级；若 owner 自身也阻塞在另一个 rt_mutex 上，则
     更新它在那个 mutex 等待表中的位置并继续沿 owner 链传播，最多
     32 层。
   - `sched_set_pi_boost()` 写入 `pi_priority` 并更新 effective
     `sched_class`；READY/queued 状态下先按旧优先级出队，再按新
     class/priority 入队，RUNNING/BLOCKED 状态只更新字段。READY 任务能
     抢占目标 CPU 当前任务，或当前运行任务被降级时，设置目标 need_resched
     并按本地/远端发送 reschedule IPI/self-IPI。
   - `rt_mutex_unlock()` 把 owner 从 held 链移除，直接把所有权转移给
     最高优先级等待者，清空它的 `pi_blocked_on`/`pi_waiter_prio`，把
     锁的 held_node 挂到新 owner。旧 owner 和新 owner 都重新计算
     `pi_priority`。新 owner 在仍持 PI 锁且 IF=0 时通过
     `task_unblock()` 唤醒，避免 pending self-IPI 在唤醒前把 unlock
     路径打断。
   - `rt_mutex_trylock()` 支持非阻塞获取；非 owner 调用
     `rt_mutex_unlock()` 返回 false，不破坏状态。
   - 普通 `mutex` 不获得 PI；其优先级反转行为保留，作为与 rt_mutex 的
     对照实验。
   - 不实现递归锁（同任务重入 panic）、超时等待、死锁检测、owner 退出
     自动释放、优先级继承的等待者公平性以外的策略。

6. **验证**
   - `selftest=rt-order`：RT 优先级顺序、RT 抢占 fair、FIFO 不被 tick
     轮转、RR 10-tick 轮转、同优先级 FIFO 不轮转。
   - `selftest=rt-wake`：同 CPU fair 任务唤醒 RT80 worker，用 worker
     记录的 tick 验证它和 waker 的信号发生在同一 tick（self-IPI 路径，
     不是等下一 tick 的 fair 轮转）。
   - `selftest=rt-mutex`：普通 mutex 的优先级反转对照、普通任务 owner
     的 rt_mutex 继承与恢复、两级 PI 链（H -> M -> L）。
   - `selftest=rt-mutex-smp`：SMP=4 下 L 在 CPU1、H 在 CPU2，H 阻塞后
     L 在 CPU1 继承优先级并跑过 RT medium，再释放锁给 CPU2 的 H。
   - `selftest=rt-perf`：阶段 8a 同一 1 ms 绝对 deadline 场景，把 main
     换成 RT FIFO 80；仍由 fair hog 在 main 睡眠时运行。用于和
     `test-perf` 的 fair 基线对照。
   - `make test-rt` 串联上述 RT 测试；完整回归仍包括阶段 1a/2–7 和
     phase 8a。

## 后果

- 阶段 7 的 fair 权重、vruntime、迁移和负载均衡不变；fair 任务仍按
  tick 记账。新增 RT 类可运行于 1 kHz + hrtimer 时间基准上。
- FIFO RT 的让出只能由阻塞、固定优先级抢占、显式 yield 或被更高 RT
  打断触发；RR 只有 10 tick 量子耗尽时轮转。tick 仍会为超时唤醒
  设置 need_resched，因此等待中的 tick timeout 不会被 FIFO 屏蔽。
- RT 任务不参与负载均衡；创建时 pinned，effective-RT 或 rt_mutex
  等待者不能改绑。这牺牲了 RT 迁移能力，换取单队列/PI 图简单。
- PI 使用全局锁，跨 CPU rt_mutex 操作串行化；在 SMP=4 的 PI 测试中
  能工作，但不是可扩展的多锁实现。
- 继承优先级会让 NORMAL owner 临时进入 RT 队列（或使 RR owner 变为
  FIFO 语义）；释放最后一个等待者后恢复基础 class/priority。NORMAL owner
  在提升期间不推进 fair vruntime，恢复 fair 时沿用提升前的 vruntime；这是
  当前简化实现的公平性副作用。
- 没有 RT bandwidth/throttling，FIFO RT hog 可以无限占用 CPU；也没有
  DEADLINE、cgroup RT、RT 负载均衡、RT 优先级设置系统调用或用户态接口；
  这些是后续阶段。

## 请重点审查

1. FIFO 当前任务“requeue head”规则是否符合要求的 FIFO 语义；
   RR 在 PI 提升低于基础优先级时仍保持 RR 的取舍。
2. self-IPI 立即抢占的实现边界：只在 task context / trap-return 的
   可抢占点生效，不绕过 IRQ-off、spinlock、preempt_count。
3. rt_mutex 全局 PI 锁和锁顺序；唤醒时在持 PI 锁、IF=0 下
   `task_unblock()` 是否可接受。
4. 拒绝 effective-RT/rt_mutex 等待者的 affinity 迁移是否合理；后续
   若需要 RT 迁移，应先把 PI 图与等待节点一起迁移。
5. rt_mutex 的功能边界：无超时/递归/死锁检测/owner 退出释放；这些是否
   必须在下一阶段补上。
6. 性能对比只有 1 个 fair hog 的 1 ms deadline 场景；是否还需要多 hog、
   多 RT 优先级、CPU 隔离或 IRQ 风暴场景来证明 RT 的收益。
