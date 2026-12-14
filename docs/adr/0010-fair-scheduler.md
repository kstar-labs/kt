# ADR 0010: 阶段 7a 多调度类、fair 调度与 task_set_affinity

- 日期：2026-12-15
- 状态：接受
- 范围：阶段 7a（`sched_class`、fair/idle 两类、weight/vruntime、固定 tick
  验收）以及用户要求的 `task_set_affinity` READY/BLOCKED 迁移基础
- 前提：`phase6-complete`、`smp-bridge`；7b 的 per-CPU rq/timer/唤醒已在
  `smp-bridge` 中实现

## 背景

阶段 3–6 与 SMP bridge 的运行队列仍是 per-CPU FIFO：任务 READY 后按到达顺序
轮转，没有策略对象，也没有权重或 vruntime。阶段 7a 要把调度策略从 FIFO 中
抽出来：提供 `sched_class` 风格接口，先实现 fair 与 idle 类，用固定的 tick
窗口验证 1:2 权重，并保留一个可替换的类优先级表（阶段 8 的 RT 类插到 fair
前面）。

用户同时要求实现 `task_set_affinity`。计划 7c 的首个迁移步骤也只是 READY
任务迁移；本阶段把 READY（入队/未入队）和 BLOCKED（off-CPU）的显式 affinity
修改做可验证的基础，正在运行任务的迁移仍留到后续，因为没有停机点/远端
协调就不能保证任务不会同时出现在两颗 CPU 上。

## 决策

1. **调度类接口与优先级：**
   新增 `include/sched_class.h`，接口为
   `enqueue`/`dequeue`/`pick_next`/`tick`。`struct task` 增加
   `const struct sched_class *sched_class` 和通用 `on_rq` 标志。
   `kernel/sched.c` 用静态优先级表：

   ```text
   fair  (higher) -> idle (fallback)
   ```

   `sched_schedule()` 按表依次调用 `pick_next()`，不包含 fair 的策略分支；阶段 8
   可在表首插入 RT 类。idle 任务永不进入任何类队列，idle 类总是返回本 CPU 的
   `idle_task`。fair 类使用本 CPU 的 `cpu->runq`；其他类将来可以增加自己的队列。

2. **fair 类与 vruntime：**
   `cpu->runq` 现在按 `vruntime` 升序排列；`fair_pick_next()` 取队首（最小
   vruntime），`fair_enqueue()` 做稳定排序（相同 vruntime 排到已有元素之后），
   `fair_dequeue()` 用于 affinity 迁移。`runtime_ticks` 记录 fair 任务实际运行
   过的 tick 数，供验收和后续负载指标使用。

   权重没有 nice 映射：默认 `SCHED_WEIGHT_DEFAULT=1024`，范围为
   `SCHED_WEIGHT_MIN..SCHED_WEIGHT_MAX`。每个 timer tick 的 vruntime 增量为：

   ```text
   delta = 1024 * 1024 / weight
   ```

   因此 weight=1024 每 tick 增加 1024，weight=2048 每 tick 增加 512，CPU 份额
   比例为 2:1。阶段 7a 不做 EEVDF、nice 完备映射或 cgroup。

3. **唤醒/新建任务的 vruntime 规则：**
   任务入队时先计算本 CPU 当前最小可运行 fair vruntime：取
   `runq` 队首，并显式把当前 RUNNING 的 fair 任务计入（它不在 runq 中）。
   如果任务的旧 vruntime 低于这个 floor，就把它抬到 floor；高于 floor 的保留。
   这条规则简单、可解释，并避免长睡眠/新任务因为残留的低 vruntime 获得无界
   补偿。相同 vruntime 的排序是稳定的，且不需额外 min_vruntime 字段。

4. **tick 记账与调度时机：**
   `timer` handler 在 `timer_ticks++` 后先 `task_sleep_tick()`，再调用
   `sched_tick()`；`sched_tick()` 只在本 CPU rq_lock 下调用当前任务的
   `sched_class->tick()`，fair 类推进 vruntime/runtime_ticks。timer ISR 仍只设
   `need_resched`，调度发生在 trap 返回，绝不在 IRQ 内切换。公平性验收使用
   固定 tick 数，不使用 wall-clock 阈值。

5. **权重 API：**
   `task_set_weight(task, weight)` 只改变 fair 任务的相对权重；它不重排队列，
   因为队列顺序由 vruntime 决定，权重只影响后续 tick 记账。返回 false 表示
   任务不在 fair 类，或目标 CPU 尚未 online/初始化 scheduler；无效 weight 值
   是编程错误，panic。权重值不要求 1/2；验收使用 1024 与 2048（比例 1:2）。

6. **affinity API：**
   `task_set_affinity(task, cpu)` 返回 bool，支持：
   - READY 且 `on_rq`：按 CPU 编号升序获取源/目标两把 rq_lock，从源类的队列
     dequeue，改 `cpu_affinity`，再按目标类 enqueue，设置目标 need_resched，
     必要时发送 reschedule IPI；
   - READY 且未入队：在两把 rq_lock 下更新 affinity，后续 enqueue 使用目标；
   - BLOCKED 且 off-CPU：更新 affinity；若 `wait_timed`，把 `sleep_node` 从
     源 CPU 的 sleepq 移到目标 CPU 的 sleepq，并把绝对 deadline 从源 CPU 的
     tick 域重基到目标 CPU 的 tick 域（保留剩余 tick 数，目标是每 CPU timer
     原点不同步）；
   - RUNNING/on_cpu、idle 任务、无效 CPU、offline/未初始化 scheduler：返回 false。
   本阶段不做正在运行任务的迁移、负载均衡或 CPU_AFFINITY_ANY；两次 rq_lock
   的获取顺序固定为较小的 CPU 编号先，避免 ABBA 死锁。

7. **测试策略：**
   - `tests/fair_selftest.c`（SMP=1）：3 个 fair worker，权重 A:B:C =
     1024:2048:1024，controller 睡 200 个 tick；读取每个 worker 的
     `runtime_ticks`，验证三者均非零、B/A 在 1.7..2.3、C/A 在 0.7..1.3。
     同时验证无 fair 任务时回落到 idle、idle/fair 类指针、真实 worker 循环
     计数器非零。
   - `tests/affinity_selftest.c`（SMP>=2）：controller 在 CPU0 上拒绝把正在
     运行的自己迁移到 CPU1；创建一个 READY worker 排在 CPU0 runq 后迁移到
     CPU1，检查 IPI 计数和 worker 在 CPU1 执行；创建 CPU1 上的 BLOCKED worker
     （带 tick 超时）后迁移到 CPU0，验证 sleepq/deadline 移动后它在 CPU0 超时
     醒来。为了让 tick 域偏移可测，测试在 BSP timer start 前让 AP timer 先跑
     100 ms；迁移后比较源/目标剩余 tick（允许 40 tick 误差），错误的重基会
     明显超过该误差。
   - 既有阶段 1a/2–6、SMP bridge 测试继续回归。阶段 3 无 timer，所有 fair 任务
     vruntime 相同，因此公平类退化为可预测的等权 round-robin，旧验收保持。

## 后果

- CPU0/AP 都有自己的 fair runqueue 与 vruntime；调度策略由类对象选择，fair
  权重/vruntime/idle fallback 均可验收。
- 没有 RT 类、fair 多级队列、EEVDF、nice 完整映射或 cgroup；阶段 8 才加 RT。
- 没有自动迁移、负载均衡、idle pull 或工作窃取；只有显式 READY/BLOCKED
  `task_set_affinity`。RUNNING 任务迁移仍需要后续的停机点/远端协调。
- vruntime 是每 CPU 的域；READY 迁移时按目标 CPU 的 floor 重新钳制，BLOCKED
  迁移时只移动 timeout，不改变 task 的 vruntime。per-CPU timer 原点不同步，
  所以 BLOCKED timeout 需要 deadline 重基；这是本阶段新增的重要不变量。
- timer 每个 tick 增加一次本 CPU rq_lock 获取（`sched_tick`）以及一次 sleepq
  扫描锁获取（`task_sleep_tick`）；开销比 SMP bridge 略高，但不改变 ISR 不
  调度的规则。
- 任务池分配、task exit/join、CPU hotplug、running-task migration 仍未实现；
  `task_set_affinity` 的 READY/未入队和 BLOCKED 分支当前由测试/单 BSP 任务
  创建路径覆盖，不声称支持任意并发生命周期竞态。
