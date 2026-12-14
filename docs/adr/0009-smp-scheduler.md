# ADR 0009: SMP 调度基础（每 CPU rq_lock、亲和性、跨核唤醒与 timer）

- 日期：2026-12-15
- 状态：接受
- 范围：SMP 基础（原计划 7b 的调度/唤醒部分）；不包含 7a fair、7c 迁移/负载均衡
- 前提：阶段 6（`phase6-complete`）

## 背景

阶段 6 结束时，scheduler、idle 和 LAPIC timer 仍只在 CPU0 上；AP 只走阶段 1a
的 direct idle。`task_unblock()`、wait queue、mutex 和 timer 超时都按单核实现，
全局任务池扫描也假设没有并发。用户要求“先尝试多核，再进入阶段 7”，因此本阶段
把原计划 7b 的调度/唤醒基础提前到 7a 之前，同时必须保持阶段 1a/2–6 的单核/AP
行为不变。

本阶段目标是：每颗 CPU 都能运行 pin 住的任务；任务状态/runqueue 由明确的锁
保护；跨 CPU 唤醒通过 IPI 生效；任务不会因为 wake-before-block 窗口被重复
入队或同时运行在两颗 CPU 上。不做迁移、负载均衡和公平调度。

## 决策

1. **每 CPU scheduler 状态与 AP 启动：**
   `struct cpu` 增加 `rq_lock` 和 `sleepq`。每个 CPU 的 `current`/`idle_task`/
   `runq`/`sleepq`/`rq_lock` 由 `sched_init()` 初始化。AP 入口在 `cpu_ap_entry()`
   中创建由 AP 栈支撑的静态 `ap-idle` 任务，完成 `sched_init()` 和
   `timer_start()` 后才置 `online`；BSP 的 boot task 仍是 CPU0 的 idle task。
   只有一个 CPU 的 scheduler 就绪后，BSP 才允许向它 enqueue/唤醒任务。

2. **固定亲和性：**
   `struct task` 增加 `cpu_affinity`；`task_create_on(cpu, ...)` 指定目标 CPU，
   `task_create()` 钉在当前 CPU。任务创建后不迁移；`sched_enqueue()` 只把它
   挂到目标 CPU 的 runqueue。没有 `task_set_affinity`、CPU hotplug 或负载均衡。

3. **Scheduler 锁契约：**
   每个 CPU 只用本 CPU 的 `rq_lock` 决定 next；它保护 runqueue、`current`/
   `idle_task`、本 CPU 任务的 state/on_cpu/wake_pending 以及 sleepq。决定完成后
   先释放 `rq_lock`，再调用 `task_switch_raw()`。远端操作只锁目标 CPU 的
   `rq_lock`。

   **关键时序：** `spin_unlock(&cpu->rq_lock)` 会为旧 current 任务执行
   `preempt_enable()`；因此必须先把 `rq_lock` 释放完，再发布新的
   `cpu->current`。若先写 `current = next` 再 unlock，`preempt_enable()` 会
   扣到 next 任务的 `preempt_count`，导致 underflow。实现中 `prev->on_cpu = false`
   和 `next->on_cpu = true` 在锁内完成，`current` 指针在 unlock 后、真正切换
   前发布；此时 next 已经是 RUNNING/on_cpu，远端唤醒不会把它错误入队。

4. **`on_cpu`/`wake_pending` 与跨 CPU 唤醒：**
   BLOCKED 任务被远端唤醒时在目标 `rq_lock` 下检查 `on_cpu`：
   - 若任务仍 on_cpu，只置 `wake_pending`，由该 CPU 自己的 scheduler 在
     `task_block()`/trap 返回路径重新入队；
   - 若任务不在 CPU 上，置 READY 并挂入目标 runqueue。
   `task_unblock()`/`sched_enqueue()` 在目标 `rq_lock` 下设置目标
   `need_resched`；目标不是当前 CPU 时发送 reschedule IPI（向量 `0xF1`）。
   新 reschedule IPI 只计数、置 `need_resched`、EOI，不调度。原 `0xF0` 普通 IPI
   保持不变。任务不会被远端改写栈或寄存器现场。

5. **Timer：**
   BSP 在启动 AP 之前用 PIT 对 LAPIC timer 做一次 10 ms 标定，保存
   ticks/interrupt；各 CPU 的 `timer_start()` 使用该值启动自己的周期 timer，
   AP 不再并发使用 PIT。每 CPU 的 tick 增加到自己的 `timer_ticks`，并调用
   `task_sleep_tick()` 扫描本 CPU 的 sleepq。timer tick 不获取任何 waitqueue/
   mutex 锁；超时唤醒只清 `sleep_node`/`wait_timed` 并唤醒任务，残留的
   `wait_node` 由等待者重新运行时清理。`sched_wake_locked()` 是 timer 在已持有
   本 CPU `rq_lock` 时使用的锁内唤醒入口。

6. **等待/阻塞的锁序：**
   外层条件锁（wait queue 或 mutex 内部 spinlock）先于目标 CPU 的 `rq_lock`。
   `task_prepare_block()` 在调用者持有条件锁时获取本地 `rq_lock`，一次性设置
   BLOCKED、可选 deadline/sleepq，并插入 wait_node。唤醒方在条件锁下更新条件、
   摘除 wait_node，再调用 `task_unblock()`；后者只取目标 `rq_lock`。timer 只取
   本地 `rq_lock`。因此不存在 `rq_lock -> waitqueue lock` 方向。
   `sched_schedule()` 不获取任何条件锁；`task_block()` 不再自行取消
   `wake_pending`，统一交给 scheduler 处理。

7. **AP 启动模式：**
   `smp_set_ap_scheduler()` 在 BSP 启动 AP 前设置模式。normal 启动和
   `selftest=smp` 启用 AP 的 scheduler/idle/timer；阶段 1a 的 SMP 矩阵以及阶段
   2–6 的单核 selftest 仍让 AP 走阶段 1a direct idle。这样旧验收的 AP 行为、
   timer masked 断言和单核计时语义不被改变，同时 normal 多核启动真正具备每 CPU
   调度能力。

8. **测试与验收：**
   `tests/smp_selftest.c` 创建每 CPU 一个 pinned stress worker、CPU0 controller、
   CPU1 wake worker 和 CPU0/CPU1 两个 mutex worker。验收：
   - 每个 worker 在入口校验自己的 affinity 与 `this_cpu()->cpu_index`；
   - 跨 CPU 普通 spinlock 累加共享计数；
   - controller 等 CPU1 wake worker 真正 BLOCKED 且 off-CPU 后才 signal，并检查
     CPU1 的 reschedule IPI 计数增加；
   - 两个 CPU 的 mutex worker 做 read-yield-write，检查共享计数；
   - 检查每 CPU timer tick、idle/task canary、当前上下文和 timer 状态。
   `make test-smp` 拒绝 `SMP<2`；`test-smp-matrix` 默认跑 2/4，另外手工验证了
   SMP=8。阶段 1a/2–6 的旧测试和 normal SMP=1/4/8 启动均作为回归。

## 后果

- SMP=2/4/8 上每个 CPU 都有独立 scheduler/idle/timer，pinned 任务和跨 CPU
  spinlock/mutex 可用；跨 CPU wait 唤醒通过 reschedule IPI 生效。
- 仍然只有 per-CPU FIFO 调度，没有公平/RT 调度；没有迁移、负载均衡、idle
  pull、工作窃取、CPU hotplug 或 `task_set_affinity`。这些留给 7a/7c。
- `MAX_TASKS` 从 8 提高到 16，以容纳 SMP 自测和后续任务；任务池分配/任务退出
  仍没有全局锁，当前只在 BSP 创建任务。跨 CPU 并发创建/退出需要后续补充。
- timer tick 仍按 1 kHz 周期执行，没有 tickless/timer wheel；每 CPU sleepq
  替换了阶段 6 的全局任务池扫描，timer 不再取 waitqueue 锁。
- `rq_lock` 的锁序契约是 condition lock -> target rq_lock；timer 只取本地
  rq_lock；尚未引入锁顺序检查器。
- 没有引入 `preempt_schedule_depth`。当前状态由 per-task `preempt_count`、本地
  IF 和每 CPU `rq_lock` 保护；后续公平调度或更多抢占入口可能需要 per-task
  depth。
- AP 的 timer 标定复用 BSP 的 ticks/interrupt，假设同一机器上 LAPIC timer
  频率一致；没有 per-CPU 单独标定。
- 单核阶段 1a – 6 的 direct-idle/单核验收语义保留；normal 和 SMP bridge 才
  启用每 AP scheduler。

## 后续修订（阶段 7a，ADR 0010）

- 上面的“per-CPU FIFO 调度”已被阶段 7a 的 `sched_class` 框架替换：每个 CPU
  仍有独立的 fair runqueue/rq_lock/current/idle，但 READY 任务由 fair 类按
  vruntime 排序，idle 类作为 fallback。
- `task_set_affinity()` 现在可以对 READY（入队/未入队）和 BLOCKED off-CPU
  任务显式改绑：READY 迁移在不同 CPU 的 rq_lock 下 dequeue/enqueue；BLOCKED
  迁移会移动 sleepq，并把 timeout 重基到目标 CPU 的 tick 域。正在运行任务的
  迁移仍未实现。锁序、per-CPU timer 标定、reschedule IPI 和 on_cpu/
  wake_pending 约束保持不变。
