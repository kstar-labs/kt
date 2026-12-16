# ADR 0011: 阶段 7c 公平任务迁移、唤醒放置与 idle pull

- 日期：2026-12-15
- 状态：接受
- 范围：阶段 7c 的 pinned/unpinned fair 任务、创建/唤醒放置、idle pull、负载
  指标与 switch-out 签收；完成阶段 7 总计验收
- 前提：`phase7a-complete`、`smp-bridge`；每 CPU rq/timer/唤醒和 fair 类已在
  7a/7b 建立

## 背景

7a/7b 之后，任务可以显式 `task_set_affinity()` 在 READY/BLOCKED 状态迁移，但
没有自动迁移或负载均衡；每个任务默认钉在创建 CPU。学习计划 7c 要求：

- READY 任务可迁移，源 CPU 摘除、目标 CPU 入队，处理两把 rq 锁的顺序；
- 唤醒尽量放到负载较轻的 CPU；
- 空闲 CPU 主动从忙 CPU 拉 fair 任务；
- 负载指标先用简单指标（`nr_running`、权重和或 vruntime 位置）；
- pinned 任务不得迁移，初始化阶段不迁移 RUNNING 任务。

当时还有一个必须正面处理的窗口：调度器决定切换到 next 后，会先把 prev（若为
RUNNING）重新入队、清除 `on_cpu`，然后释放 rq_lock，再调用
`task_switch_raw()`。在这段“已经 READY、但上下文保存还没完成”的窗口里，如果
另一个 CPU 把 prev 从 runq 搬走并调度，就可能在新 CPU 尚未保存旧 CPU 的完整
上下文时运行它。仅仅说“不迁移 RUNNING 任务”不足以消除这个窗口，因为此时
prev 的 state 已经是 READY。

## 决策

1. **pinned/unpinned 模型与 API：**

   `struct task` 增加 `bool pinned`；`cpu_affinity` 始终是一个具体的
   `0..CONFIG_SMP_CPUS-1`，而不是“任意 CPU”占位值。语义：

   - `task_create()`/`task_create_on()` 仍默认 pinned，保持 7a/7b 的显式绑定
     语义和已有测试；
   - `task_create_unpinned()` 创建 fair 任务，`pinned=false`，初始
     `cpu_affinity` 仍是创建 CPU，但 `sched_enqueue()` 会选最轻 CPU；
   - `task_set_affinity(task, CPU_AFFINITY_ANY)` 解除绑定；
   - `task_set_affinity(task, concrete_cpu)` 绑定到具体 CPU，并按现有规则迁移
     READY/BLOCKED 任务。

   `CPU_AFFINITY_ANY` 只在 API 入口作为哨兵使用，不存入 `cpu_affinity`。在
   RUNNING 任务上允许修改 pin 策略（ANY 或绑回当前 CPU），因为这不迁移任务；
   把 RUNNING 任务绑到别的 CPU 仍返回 false。`task_set_affinity()` 的 READY/
   BLOCKED 迁移继续遵守源/目标 CPU 编号升序锁序和 sleepq/deadline 重基规则。

2. **负载指标与放置：**

   第一版负载指标是 pair `(weight_sum, nr_running)`，其中只统计 fair 类的
   current 和 fair runq。`sched_fair_load_locked()` 遍历 runq 并加上 current；
   static task pool 很小（`MAX_TASKS=16`），O(CPUs × tasks) 的临时扫描足够，
   不引入额外的 per-CPU load 字段。选择时先比 weight_sum，再比 nr_running，
   平手保留较低 CPU 编号。

   `sched_enqueue()` 在 `pinned=false` 时调用 `sched_choose_cpu_unpinned()`，
   选择最轻在线 CPU，然后在目标的 rq_lock 下把 `cpu_affinity` 更新为该 CPU 并
   入队。pinned 任务仍严格使用自己的 `cpu_affinity`。这覆盖新建任务的初始放置。

   > 后续修订：切换窗口会先把 next 从 runq 取出，但 `cpu->current` 要等
   > `spin_unlock()` 之后才能发布。只统计 current+runq 会让该 CPU 在窗口内
   > 短暂显示为空载，权重放置测试因此偶发选错 CPU。`struct cpu` 增加
   > `next_task` 作为切换临时状态（不是维护的负载字段）：`sched_schedule()`
   > 在释放 rq_lock 前登记，`sched_finish_switch()` 签收时清空；负载扫描只计入
   > RUNNING 或 `on_rq` 的 fair current、`next_task` 和 fair runq，并按指针去重。

3. **唤醒放置：**

   `sched_unblock()` 对 `pinned=false`、BLOCKED、off-CPU 且未处于 switch-out
   窗口的任务，先选择最轻 CPU，再按升序获取源/目标两把 rq_lock：从源 sleepq
   移除超时（马上唤醒，不需要重基），更新 `cpu_affinity`，在目标 rq_lock 下
   REMOVE sleepq/置 READY/入队，设置目标 need_resched，必要时发 reschedule IPI。
   以下情况留在源 CPU 唤醒：

   - pinned；
   - `on_cpu`（BLOCKED current 的 wake-before-block 窗口）；
   - `switching_out`；
   - 目标选择恰好是源 CPU。

   这样既实现了“尽量放到轻载 CPU”，又没有在任务还在 CPU 上或上下文保存未完成
   时搬动它。

   **timeout 唤醒的特殊路径：** timer ISR 的 `task_sleep_tick()` 持有本 CPU
   rq_lock，为保持 ISR 不做跨 CPU 锁协议，超时唤醒仍在本地 CPU 入队。若源 CPU
   同时还有其他可运行 fair 任务，空闲 CPU 的 idle pull 可以在之后把它拉走；
   显式 wait queue/mutex 信号唤醒则走上述 `sched_unblock()` 放置路径。这是本
   阶段对 timer 唤醒的明确取舍，而不是遗漏。

4. **idle pull：**

   `cpu_idle_loop()` 在 `arch_irq_enable_and_halt()` 前调用
   `sched_balance_idle()`；成功后调用 `sched_schedule()` 并 `continue`，而不是
   直接 halt。`sched_balance_idle()` 的行为：

   - 本地 current 必须是 idle，且本地 rq 为空（若 rq 非空，返回 true 让 idle loop
     调度本地任务）；
   - 扫描其他在线 CPU，要求源 CPU 至少有两个 fair runnable 任务，并且 fair runq
     中存在 unpinned、READY、on_rq 且未处于 switch-out 的 victim；
   - 以源 CPU 的 weight_sum 最大者为目标（再比 nr，平手保留低 CPU 编号）；
   - 重新按升序锁住源/本地 rq_lock，复查本地仍 idle/空队列和源负载，取 runq
     尾部（vruntime 较高）的 victim，dequeue、改 affinity、入本地 fair runq，
     置本地 need_resched；释放锁后返回 true。

   “源 CPU 至少两个 runnable fair 任务”避免把一个 CPU 唯一的可运行任务抢走而
   让源空转。pinned、running/current、switch-out 中的任务不可被拉取。idle loop
   不依赖下一次 timer tick，满足“空闲 CPU 主动拉取”。

5. **锁序与并发：**

   所有双 CPU rq 操作（显式 affinity、创建/唤醒放置、idle pull）通过
   `sched_lock_cpu_pair()` 按 CPU 编号升序获取；源/目标相同则只取一把。
   wait-queue/mutex 条件锁 -> target rq_lock 的既有顺序不变；timer 仍只取本 CPU
   rq_lock；调度器不在持有 rq_lock 时切换。负载扫描每次只取一把 rq_lock，
   不嵌套，避免和双锁路径形成环。

6. **switch-out 签收（`switching_out` / `finish_task`）：**

   这是本阶段新增的关键不变量。调度器在释放 rq_lock 前：

   ```text
   prev->switching_out = true;
   cpu->finish_task = prev;
   prev->on_cpu = false;
   ```

   下一个任务运行的第一段代码负责签收：

   - 新任务走 `task_bootstrap()` 时，先调用 `sched_finish_switch()`；
   - 已有任务从 `task_switch_raw()` 返回时，在 `sched_schedule()` 的切换后路径
     调用 `sched_finish_switch()`；
   - 签收在本地 rq_lock 下清除 `finish_task` 和 `prev->switching_out`。

   所有 READY 迁移路径（`sched_balance_idle()` 的 victim 选择、创建/唤醒放置、
   显式 affinity）都跳过 `switching_out` 任务。这样 prev 虽然已经是 READY，但在
   上下文保存真正完成、next 任务签收之前，仍留在源 CPU，绝不会被另一颗 CPU
   选中。`sched_schedule()` 入口和 `sched_finish_switch()` 都检查 finish 状态；
   正常运行中不应有悬挂的 finish。

   新增 READY 迁移不能绕过这条规则；RUNNING 任务迁移本身仍未实现。这个机制是
   为迁移正确性补的，不是把 running-task migration 隐式做了出来。

7. **测试策略：**

   - `tests/balance_selftest.c`（SMP=4）：
     - spawn barrier 保持 unpinned worker runnable，验证 4 个创建放置覆盖
       CPU0..3；
     - 3 个 pinned hog + 1 个 pinned guard 在循环中检查 CPU/pinned；
     - CPU3 上 blocked waiter 解除绑定后 signal，验证唤醒放置到 CPU1；
     - CPU1 的 pinned blocker 退出后，CPU0 保留两个 unpinned READY 任务，验证
       CPU1 idle pull 主动拉取；
     - 检查类、canary、最终 affinity 和动态统计行。
   - `tests/balance_stress_selftest.c`（SMP=4/8）：
     - 8 个 unpinned worker、4 个 pinned anchor、64 轮 barrier；每轮所有
       worker 阻塞后 controller 一次唤醒，等待恰好 N 个 done，再等所有 worker
       再次阻塞才进入下一轮；
     - 统计迁移次数、实际运行 CPU 集合、每轮完成数、`seen_round`、canary、
       anchor pinned 状态；至少 4 颗 CPU 运行过 worker；
     - 任何丢任务/重复执行都会让 done 计数不匹配或 wait 超时，死锁会由 harness
       timeout 捕获。
   - `sched_balance_idle()` 的 victim 入口额外断言 victim 不是 on_cpu、不是
     switching_out、state=READY 且 affinity 与源 CPU 一致。
   - 测试读取 `cpu_affinity` 与 local CPU 时，必须关闭中断后再做快照；否则
     unpinned worker 在两次读取之间被抢占并迁移，会产生假的 mismatch 报告。

8. **验证目标：**

   `make test-balance SMP=4`、`make test-balance-stress SMP=4/8`；
   `make test-phase7c` 串起三者；`make test-phase7` 汇总阶段 7 全部验收。
   既有 phase1a matrix、phase2–6、SMP bridge、fair 和 affinity 继续作为回归。

## 后果

- 默认 `task_create()` 仍 pinned，旧 API 和旧测试语义不变；只有显式
  `task_create_unpinned()` 或 `CPU_AFFINITY_ANY` 才参与自动迁移。
- unpinned fair 任务在创建、显式唤醒和 idle pull 时获得负载均衡；pinned 任务
  始终固定在具体 CPU。
- 负载指标是临时扫描，没有 per-CPU 维护的 O(1) 负载字段；在 `MAX_TASKS=16`
  的小内核中足够，后续任务池扩大时需要重新评估。
- TIMER 超时唤醒不做跨 CPU 放置；显式信号唤醒和 idle pull 是自动迁移的两个
  入口。若未来要求 timer 唤醒也立即选轻载 CPU，需要把超时扫描从 ISR 锁域中
  拆出，或增加延迟放置标志，而不是在 timer ISR 里拿两把锁。
- READY 迁移看到 `switching_out` 时留在源 CPU；这是正确性优先的保守行为。
  finish 窗口通常只有几条指令，不会改变常规任务分配。
- 没有实现 RT load balancing、NUMA、工作窃取、cgroup、CPU hotplug 或 RUNNING
  任务迁移；没有硬 CPU mask（只有具体 CPU 或 ANY）。
- `sched_balance_idle()` 的源选择要求源负载至少 2，某些“源只有 1 个任务但
  另一 CPU 空闲”的情况不会搬运，因为源本身可以运行该任务。

## 备选方案

- **只用 nr_running 做负载指标：** 更简单，但权重任务和轻量任务会被视为等价；
  采用 weight_sum 为第一关键字、nr 为第二关键字。
- **在 timer tick 中顺手做负载均衡：** 实现简单，但空闲 CPU 可能要等 tick 才会
  拉取，且 timer 已持本地 rq_lock；本阶段按计划要求从 idle loop 主动拉取。
- **迁移 current/running 任务：** 需要停机点、远端寄存器/栈协调和退出条件；
  本阶段明确不做，并用 switching_out 关闭 READY 的上下文保存窗口。
- **要求所有自动迁移都走显式 `task_set_affinity`：** 不能覆盖唤醒放置和空闲
  拉取；本阶段把放置和 idle pull 作为调度器内部路径，但复用相同的双 rq_lock
  锁序。
- **在 timer ISR 内直接做超时唤醒放置：** 需要在 ISR 中释放/重建本地锁并获取
  远端 rq_lock，破坏“timer 只取本地 rq_lock”的简单规则；保留本地唤醒和后续
  idle pull 更保守。

## 请重点审查

1. 默认 pinned、显式 unpinned 的 API 取舍是否合适；旧 `task_create()` 是否应该
   继续保持 pin；
2. 负载指标 `(weight_sum, nr_running)` 和源 CPU “至少两个 fair runnable”的门槛；
3. idle pull 取 runq 尾部（最高 vruntime）victim 是否合理，是否需要改为按
   victim 的 weight/vruntime 组合选择；
4. timer 超时唤醒保留本地、依赖 idle pull 的取舍是否可接受；
5. switch-out 签收（`switching_out`/`finish_task`）是否应保留在最小实现中，以及
   其检查是否足够；
6. 唤醒放置和创建放置的近似性：负载是扫描时的快照，并发创建/唤醒会在锁释放
   后改变负载。
