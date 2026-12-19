# 阶段 7a：调度类、fair 调度、权重/vruntime 与 affinity

- 日期：2026-12-15
- tag：`phase7a-complete`
- 前提：`phase6-complete`、`smp-bridge`
- 范围：`sched_class`、fair/idle 类、weight/vruntime、固定 tick 公平验收，以及
  用户要求的 READY/BLOCKED `task_set_affinity`
- 协作说明：用户要求“7a：多调度类、fair 调度和权重、vruntime，task_set_affinity
  做这些吧”；实现由 AI 完成，用户审查。

## 实现

- `include/sched_class.h`
  - 新增 `struct sched_class`：`enqueue`/`dequeue`/`pick_next`/`tick`；
  - `sched_class_fair` 和 `sched_class_idle` 两个类对象；
  - 权重常量：默认 1024，范围 1..1048576；无 nice 映射。
- `include/task.h`
  - `struct task` 增加 `sched_class`、`on_rq`、`weight`、`vruntime`、
    `runtime_ticks`；
  - 声明 `task_set_weight()` 和 `task_set_affinity()`。
- `kernel/sched_fair.c`
  - fair runqueue 复用 per-CPU `cpu->runq`，按 vruntime 升序；相等 vruntime 稳定
    到达顺序；
  - `fair_pick_next()` 取最小 vruntime；`fair_dequeue()` 用于 affinity；
  - 每 tick 的 vruntime 增量为 `1024*1024/weight`，同时 `runtime_ticks++`；
  - 入队 floor 规则：取 runq 队首与当前 fair 任务的最小 vruntime，把入队任务
    的 vruntime 钳到不低于该 floor；高 vruntime 不降。
- `kernel/sched_idle.c`
  - idle 类永不入队，`pick_next()` 返回本 CPU 的 idle task；作为最后 fallback。
- `kernel/sched.c`
  - 静态优先级表 `fair -> idle`；`sched_schedule()` 通过类对象选 next，不写死
    fair 策略；
  - 通用 `sched_class_enqueue/dequeue` 校验 `on_rq`；
  - 新增 `sched_tick()`：timer ISR 调用，在本地 `rq_lock` 下调用当前任务的
    `sched_class->tick()`；**不调度**；
  - `sched_schedule()` 的 rq_lock 释放 -> current 发布顺序保持不变；
  - `task_set_weight()`：fair-only，不重排队列，目标 scheduler 未 ready 时返回
    false；
  - `task_set_affinity()`：READY/on_rq 队列迁移、READY/未入队只改 affinity、
    BLOCKED off-CPU 移动 sleepq/重基 deadline；RUNNING/on_cpu/idle/无效或离线
    CPU 返回 false；两把 rq_lock 按 CPU 编号升序获取；READY 迁移设置目标
    need_resched 并发送 reschedule IPI。
- `kernel/task.c`
  - boot/AP idle 任务初始化 `sched_class = idle`、`on_rq=false`、权重/vruntime/
    run ticks；普通任务初始化为 fair 类；
  - `sched_init()` 增加 idle class 断言。
- `arch/x86_64/trap.c`
  - timer handler 在 `task_sleep_tick()` 之后调用 `sched_tick()`；仍设置
    `need_resched`、EOI，不在 ISR 调度。
- `tests/fair_selftest.c`
  - 3 个 fair worker，权重 A:B:C=1024:2048:1024，controller 睡 200 tick；
    读取 `runtime_ticks` 验收比例，并验证无 fair 任务时 idle fallback、类指针、
    实际 worker 循环计数。
- `tests/affinity_selftest.c`
  - SMP>=2：拒绝 RUNNING 迁移和无效 CPU；
  - READY worker 从 CPU0 runq 迁移到 CPU1，检查目标 IPI 计数与 CPU1 执行；
  - BLOCKED（带 tick 超时）worker 从 CPU1 移到 CPU0，检查 sleepq/剩余 timeout
    重基后在 CPU0 超时醒来；
  - 测试刻意让 AP timer 先于 BSP timer 运行 100 ms，制造可观测的 tick 域偏移。
- `include/selftest.h`、`kernel/main.c`、`Makefile`
  - 新 token `selftest=fair`/`selftest=affinity`；
  - `test-fair`、`test-affinity`、`test-phase7a`；
  - fair test 强制 SMP=1；affinity test 要求 SMP>=2；
  - phase2–6、fair 单核测试仍让 AP 走 direct idle；affinity 测试启用 AP
    scheduler。

## 验证

最终代码在 `make clean` 后重新构建：

- `make test-fair` 连续 5 次 PASS；
- `make test-affinity SMP=2` 连续 5 次 PASS；SMP=4 连续 3 次 PASS；SMP=8
  额外 1 次 PASS；
- `make test-phase7a` PASS；
- `make test-phase6`、`phase5`、`phase4`、`phase3`、`phase2` 全部 PASS；
- `make test-matrix` 阶段 1a SMP=1/2/4 为 3/3 PASS；
- `make test-smp` SMP=2/4/8 全部 PASS（公平调度下旧 SMP bridge 回归）；
- normal 启动 SMP=1/4/8 均进入 idle，无 panic。

最终结果行：

```text
fair: window=200 a=50 b=100 c=50
TEST PASS: fair-idle
TEST PASS: fair-class
TEST PASS: fair-weight
TEST PASS: fair-no-starve
TEST PASS: fair

affinity: cpus=2 timeout_ticks=200 resched1=2
TEST PASS: affinity-running-reject
TEST PASS: affinity-ready
TEST PASS: affinity-blocked
TEST PASS: affinity
```

SMP=4/8 的 affinity 行对应为 `cpus=4`/`cpus=8`。串口快照：

- `docs/logs/phase7a-fair-smp1.log`
- `docs/logs/phase7a-affinity-smp2.log`
- `docs/logs/phase7a-affinity-smp4.log`
- `docs/logs/phase7a-affinity-smp8.log`

## 失败、修复与自查

- 实现中自查发现 `task_init_ap_idle()` 的调度类曾被批量替换成 fair；已修正为
  idle，并在 `sched_init()` 增加 `idle_task->sched_class == idle` 断言。该断言
  在后续 AP 启动路径直接挡住错误。
- 设计阶段确认了一个非显然问题：`timer_ticks` 是**每 CPU 独立原点**的。BLOCKED
  任务带 timeout 改绑 CPU 时，如果只移动 sleepq 而不重基绝对 deadline，目标 CPU
  会按错误的 tick 域计时。实现改为在源 CPU tick 域计算剩余 tick 数，再写入
  目标 CPU tick 域；测试通过 AP/BSP 100 ms 的刻意偏移覆盖该点。
- 没有其他未解释的运行期失败。

## 负向注入（均已恢复并通过最终回归）

1. **fair tick 忽略权重**（delta 固定为 base）：3 个 worker 的 runtime 变为
   `a=67 b=67`（期望 B 约 2×A），测试失败。
2. **fair enqueue 不按 vruntime 排序**（总插队尾）：`a=68 b=67`，权重比例
   验收失败。
3. **BLOCKED 迁移只改 affinity、不搬 sleepq**：源 CPU timer 在旧 sleepq 找到
   任务时触发 `PANIC: sched_wake_locked: task 3 affinity mismatch`。
4. **BLOCKED 迁移搬 sleepq 但不重基 deadline**：测试报
   `PANIC: affinity: timeout was not rebased before=200 after=300`，正好对应测试
   创建的 100 tick 域偏移。

## 观察

- 200 tick 窗口下，3 个等/倍权任务的 runtime 正好为 50/100/50；固定 tick
  计数和 `runtime_ticks` 比 busy-loop 计数更稳定。
- 阶段 3/4/5/6 的无 timer/等权场景不需要修改验收；fair 类的 floor/排序在
  等权时退化为可预测 round-robin。阶段 3 仍保留原日志，但阶段 7a 已把 run
  queue 从 FIFO 升级为 fair 类。
- `sched_tick()` 每个 timer tick 多取一次本地 `rq_lock`；timer ISR 仍不调度，
  trap 返回路径的锁序和 `current` 发布顺序没有被破坏。
- `task_set_affinity()` 的 READY 迁移是 7c 第一个迁移动作的基础；running task
  迁移还不是本阶段能力，因此 API 明确返回 false，而不是制造双 CPU 运行风险。

## 请重点审查

1. fair 的 vruntime floor 规则（runq 队首 + 当前 fair 任务）是否可接受，以及
   长睡眠任务不保留无界低 vruntime；
2. 权重刻度（默认 1024、无 nice 映射）和 `1024*1024/weight` 的 tick delta；
3. `sched_class` 优先级表和 idle fallback 是否满足阶段 8 插入 RT 类；
4. `task_set_affinity()` 的 READY/BLOCKED 语义、两把 rq_lock 的升序锁序、
   running/idle/offline 返回 false，以及 timeout 重基；
5. 测试使用 3 个任务 1:2:1、200 tick 窗口和固定容差是否足够；是否要再加
   “恰好两个任务 1:2”的独立窗口；
6. 是否接受把 running-task migration、自动迁移/负载均衡留到 7c。
