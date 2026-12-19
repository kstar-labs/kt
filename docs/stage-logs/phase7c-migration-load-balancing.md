# 阶段 7c：迁移、唤醒放置与 idle pull

- 日期：2026-12-15
- tag：`phase7c-complete`、`phase7-complete`
- 前提：`phase7a-complete`、`smp-bridge`
- 范围：pinned/unpinned fair 任务、创建/唤醒放置、负载指标、idle pull、
  switch-out 签收，以及阶段 7 总计验收
- 协作说明：用户要求“好的，现在完善阶段7。这个阶段要好好测试。”实现由
  AI 完成，用户审查。

## 目标

在 7a 的显式 READY/BLOCKED `task_set_affinity()` 和 7b 的 per-CPU
rq/timer/跨核唤醒之上，让 fair 任务可以自动移动：

- READY/off-CPU 任务的迁移要处理两把 rq_lock 的顺序；
- 新任务/显式唤醒尽量放到负载较轻的 CPU；
- 空闲 CPU 主动从忙 CPU 拉任务，而不是等下一次 tick；
- 绑定（pinned）任务不迁移；
- 初始不做正在运行任务迁移；
- 用多轮压力测试覆盖丢任务、重复入队、死锁和 affinity 破坏。

## 实现

- `include/task.h`
  - `struct task` 增加 `pinned` 和 `switching_out`；
  - 定义 API 哨兵 `CPU_AFFINITY_ANY`；
  - 增加 `task_create_unpinned()`；
  - `task_set_affinity()` 文档扩展为 pin/unpin、READY/BLOCKED 迁移、RUNNING
    上的 pin 策略修改和 switch-out 窗口的 false 返回。
- `include/cpu.h`
  - `struct cpu` 增加 `finish_task`，标记上一任任务尚未签收的上下文切换。
- `include/sched.h`
  - 新增 `sched_balance_idle()` 和 `sched_finish_switch()`；
  - 更新 `sched_enqueue()`/`sched_unblock()` 文档，说明 unpinned 放置和 pinned/
    on_cpu/switch-out 保守路径。
- `kernel/task.c`
  - boot、普通任务、AP idle 初始化 `pinned`/`switching_out`；
  - `task_create_common()` 统一任务构造，`task_create()`/`task_create_on()` 默认
    pinned，`task_create_unpinned()` 创建 unpinned fair 任务；
  - `task_bootstrap()` 在进入任务入口前调用 `sched_finish_switch()`。
- `kernel/sched.c`
  - 双 rq_lock 工具按 CPU 编号升序取锁；
  - `sched_fair_load_locked()` 统计 fair current + runq 的 weight sum/nr；
  - `sched_find_unpinned_victim_locked()` 从 runq 尾部找最高 vruntime 的不
    pinned、READY、on_rq、非 switch-out victim；
  - `sched_choose_cpu_unpinned()` 选择最轻在线 CPU（weight_sum 优先，再 nr）；
  - `sched_enqueue()` 对 unpinned 任务选初始 CPU 并更新 affinity；
  - `sched_unblock()` 对 off-CPU、unpinned、非 switch-out 的 BLOCKED 任务做
    唤醒放置；pinned/on_cpu/switch-out 留在源 CPU；跨 CPU 时清掉将要过期的
    timeout、更新 affinity、在目标入队并发 reschedule IPI；
  - `sched_balance_idle()` 实现 idle pull，源 CPU 必须至少两个 fair runnable
    任务；victim 被搬到本地 idle CPU；
  - `sched_kick_idle_cpus()` 在 unpin READY 任务时唤醒空闲 CPU 重新检查；
  - `task_set_affinity()` 支持 pin/unpin 和 running 上的 pin 策略修改；exact CPU
    到不同 CPU 对 RUNNING/on_cpu/switch-out 返回 false；BLOCKED 迁移保持 sleepq
    和 tick 域重基；
  - 调度器释放 rq_lock 前设置 `prev->switching_out`/`cpu->finish_task`，next 任务
    在 `task_bootstrap()` 或 `sched_schedule()` 切换后路径签收；所有迁移路径
    跳过未签收任务；
  - `sched_balance_idle()` 的 victim 入口增加状态不变量断言。
- `kernel/cpu.c`
  - `cpu_idle_loop()` 在 halt 前调用 `sched_balance_idle()`；返回 true 时调用
    `sched_schedule()` 并继续循环，不直接进入 halt。
- `include/selftest.h`、`kernel/main.c`、`Makefile`
  - 新 token `selftest=balance`/`selftest=balance-stress`；
  - balance 强制 SMP=4；stress 要求 SMP>=4；
  - 新目标 `test-balance`、`test-balance-stress`、`test-phase7c`、`test-phase7`。
- `tests/balance_selftest.c`
  - 4 个 unpinned spread worker 用 spawn barrier 保持 runnable，验证初始放置
    mask=0xF；
  - 3 个 pinned hog（CPU3）+ 1 个 pinned guard（CPU2）在运行循环中验证不迁移；
  - CPU3 上 blocked waiter unpin 后 signal，验证唤醒放置到 CPU1；
  - CPU1 上 pinned blocker 阻塞后，CPU0 保留两个 unpinned READY 任务，验证 idle
    pull；
  - 额外验证 RUNNING controller 的 `CPU_AFFINITY_ANY`/当前 CPU 重新绑定不会
    移动任务；
  - 检查类、canary、最终 affinity 和动态统计行。
- `tests/balance_stress_selftest.c`
  - 8 个 unpinned worker + 4 个 pinned anchor（CPU0..3）+ CPU0 controller；
  - spawn barrier 后 64 轮；每轮所有 worker 先阻塞，controller 一次唤醒全部，
    等待恰好 8 个 done，再等所有 worker 重新阻塞；
  - 检查未丢任务、未重复完成、所有 worker seen_round=64、至少 4 颗 CPU 运行过
    worker、迁移次数非零、anchor pinned/canary；
  - 测试读取 affinity/local CPU 时关闭本地中断，避免被抢占后迁移造成假阳性。
- `tests/affinity_selftest.c`、balance/stress 等待 helper
  - BLOCKED/off-CPU 等待同时要求 `!switching_out`，避免在签收窗口调用迁移 API
    时得到预期的 false。

## 验证

最终代码在 `make clean` 后重新全量构建。

- `make test-phase7`：10/10 启动 PASS
  - `test-fair SMP=1`：`fair: window=200 a=50 b=100 c=50`
  - `test-affinity SMP=2/4/8`：`affinity: cpus=2/4/8 timeout_ticks=200 resched1=2`
  - `test-smp SMP=2/4/8`：`smp: online=N/N`、SMP bridge 全部 PASS
  - `test-balance SMP=4`：`balance: spread=4 wake_cpu=1 pull_cpu=1`
  - `test-balance-stress SMP=4`：
    `balance-stress: cpus=4 rounds=64 workers=8 migrations=289`
  - `test-balance-stress SMP=8`：
    `balance-stress: cpus=8 rounds=64 workers=8 migrations=445`
- `make test-matrix`：阶段 1a SMP=1/2/4 共 3/3 PASS；
- `make test-phase2`、`phase3`、`phase4`、`phase5`、`phase6` 全部 PASS；
- 合计 18 次 QEMU 启动均为 `RESULT: PASS`，无 `PANIC:`/`TEST FAIL`。
- 最终测试版本重复运行：
  - `test-affinity SMP=4` ×20 PASS；
  - `test-balance SMP=4` ×20 PASS；
  - `test-balance-stress SMP=4` ×20 PASS；
  - `test-balance-stress SMP=8` ×20 PASS。
- 正常启动（不带 selftest）SMP=1/4/8 各运行到 `smp: online=N/N` 后进入 idle，
  2 秒超时退出前串口无 `PANIC:`。
- 串口快照：
  - `docs/logs/phase7c-balance-smp4.log`
  - `docs/logs/phase7c-stress-smp4.log`
  - `docs/logs/phase7c-stress-smp8.log`

## 失败、修复与自查

1. **压力测试的 affinity/CPU 假阳性。** 早期 stress 偶发
   `PANIC: balance-stress: task 6 affinity 3 on cpu 3`。诊断版本捕获到两次读取
   之间任务已被抢占并迁移：测试先读 `task->cpu_affinity`，再读
   `this_cpu()->cpu_index`，中间允许抢占；unpinned worker 作为 READY 任务被
   别的 CPU 合法迁移后，两次快照不一致。修复是测试用本地关中断做原子快照；
   这不是运行期 affinity 破坏。当前最终版本的 4×20 重复运行没有再复现。
2. **switch-out 窗口审计。** 在分析迁移并发时确认了真实窗口：调度器把 prev
   重新入队、清除 `on_cpu` 并释放 rq_lock 后，要等 `task_switch_raw()` 才保存
   完上下文；若另一个 CPU 在这段时间搬运 READY prev，理论上会在旧上下文保存
   前运行它。实现增加 `switching_out`/`finish_task`，由 next 任务签收；迁移
   路径跳过未签收任务。这个机制没有用“运行任务迁移”绕过限制，而是收紧 READY
   迁移的可见性。
3. **新增 switch-out 规则后旧 affinity 测试失败。** 最终全量回归曾出现
   `PANIC: affinity: BLOCKED migration failed`。原因是测试 helper 只看
   `state=BLOCKED && !on_cpu`，可能在 next 任务尚未签收时立刻调用
   `task_set_affinity()`，而新规则对 `switching_out` 返回 false。修复是
   `wait_task_blocked_offcpu()` 同时等待 `!switching_out`，并更新了 task.h 的
   返回语义说明；之后 affinity SMP=4 ×20 和完整矩阵都通过。这个失败验证了新
   契约被测试覆盖，而不是调度器死锁/丢唤醒。
4. **stress 的“每颗 CPU 都必须运行 worker”过强。** 当只有部分 CPU 有 pinned
   anchor 时，空闲 CPU 会通过 idle pull 把 worker 拉走，某颗 CPU 可能从未运行
   worker；这是 7c idle pull 的预期效果，不是丢失任务。最终采用 4 个 anchor
   覆盖 CPU0..3，并把验收改为“至少 4 颗 CPU 运行过 worker”（SMP=8 下只 pin
   前 4 颗）。每轮仍然等待全部 8 个 worker 完成/阻塞，因此丢任务和重复完成
   仍会被捕获。
5. **spawn 放置不稳定。** worker 若在 controller 创建下一个任务前就运行/阻塞，
   创建时的 load 会变化，初始放置可能不铺满。测试用 `spawn_go`/`spread_go`
   让新任务在放置批次完成前保持 runnable；这是测试同步，调度器的放置逻辑仍是
   基于当时的 load 快照。
6. **没有修改已有阶段的调度语义来“凑测试”。** phase1a/2-6 和 SMP bridge 的
   旧验收全部保持；新增自动迁移只在 unpinned 任务上生效，默认
   `task_create()`/`task_create_on()` 仍 pinned。

## 负向注入（均已恢复并通过最终回归）

1. **关闭 unpinned 创建放置**（`sched_enqueue()` 总是使用当前 affinity）：
   `PANIC: balance: initial placement did not spread (mask=0x1)`。
2. **关闭唤醒放置**（`sched_unblock()` 总留在源 CPU）：
   `PANIC: balance: waiter wake placement cpu=3 pinned=0`。
3. **关闭 idle pull**（`sched_balance_idle()` 直接返回 false）：
   QEMU 在 10 秒后超时，`TEST PASS: balance-idle-pull` 等标记缺失。
4. **允许 pinned victim 被 idle pull**（victim 过滤去掉 `!pinned`）：
   `PANIC: balance: pinned worker 8 is not on cpu 3`。

四组注入均由现有功能测试捕获；恢复源码后 `make test-phase7` 与 20× 重复测试
通过。switch-out 窗口是时序很窄的竞态，本阶段通过状态机和压力测试覆盖，没有
声称用单一注入能稳定复现。

## 观察

- 负载指标采用临时扫描而不是维护 per-CPU load 字段：`MAX_TASKS=16` 时成本可控，
  但每颗 CPU 的 load 读取仍要单独获取 rq_lock，快照之间可能变化。创建/唤醒
  放置是“尽量”，后续 idle pull 会继续纠正。
- `sched_balance_idle()` 要求源 CPU 至少两个 fair runnable 任务，因此不会为了
  一个空闲 CPU 把源 CPU 唯一的任务搬空；这符合“忙碌 CPU 才有可拉取任务”的
  简单模型。
- idle pull 取 runq 尾部（高 vruntime）victim，与 fair 的“低 vruntime 优先”
  选择同一排序字段；后续如果要做更精细的负载均衡，可以把 weight/vruntime
  组合成更完整的指标，但不应在本阶段引入 EEVDF 或 RT。
- 运行中任务的 context save 窗口必须显式建模；只有 `on_cpu`/`state` 不足以
  表达“已经 READY 但还没真正切走”。`switching_out` 是当前最小实现。
- timer 仍只取本地 rq_lock；timeout 唤醒留在本地，在源 CPU 还有别的 runnable
  fair 任务时由 idle pull 转移。显式 waitqueue/mutex signal 才有立即的唤醒放置。
- 默认 pinned 让 7a/7b 的显式 affinity 语义保持兼容；unpinned 是显式 opt-in。

## 请重点审查

1. 默认 `task_create()` 继续 pinned、unpinned 显式 opt-in 是否符合预期的
   “绑定任务不得迁移”语义；
2. `(weight_sum, nr_running)` 负载指标、源 CPU 至少两个 runnable 的门槛，以及
   取 runq 尾部 victim 的选择；
3. `switching_out`/`finish_task` 是否值得保留在这个最小内核里；它使
   `task_set_affinity()` 在签收窗口返回 false，而测试/调用者需要重试或等待；
4. timer 超时唤醒保留在本地、依赖 idle pull 的取舍是否可接受；
5. pinned、on_cpu、switch-out 三种不进迁移路径的条件是否存在遗漏；以及
   当前压力测试是否还应增加“pinned blocked wake 仍固定源 CPU”的独立用例；
6. 是否需要在下一阶段把 runqueue 负载扫描改为 per-CPU 维护的指标，或引入
   RT 类/多级公平类前先重构 `sched_fair_load_locked()`。
