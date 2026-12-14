# ADR 0012: 阶段 8a 高精度时间基准、hrtimer 与延迟观测

- 日期：2026-12-15
- 状态：接受
- 范围：RT 前置工作——TSC 时间基准、LAPIC TSC-deadline one-shot、
  hrtimer 高精度睡眠、常开延迟观测与当前 fair 调度器的性能基线
- 前提：`phase7-complete`（fair/idle、SMP 唤醒、迁移与 idle pull）

> 阶段 8 更新（ADR 0013）：timer tick 是否设置 `need_resched` 改为由
> `sched_class.tick()` 的返回值决定；fair/idle 仍返回 true，RT FIFO 返回
> false，RR 仅在时间片耗尽时返回 true。本文中“timer 中断置 need_resched”
> 的描述是阶段 8a 当时的状态。

## 背景

到阶段 7 结束，task-lab 的定时器仍是 1 kHz 周期 LAPIC timer，时间轴只有
每 CPU 的 `timer_ticks`；没有可用于亚毫秒延迟测量的时钟，也没有能按绝对
时间唤醒任务的机制。要在阶段 8 实现 RT 并比较“加 RT 前后”的调度延迟，
先需要两件事：

1. 可观测的时间基准和事件路径；
2. 在这个观测路径上测一次当前 fair 调度器的基线。

参考 avatar-next 的 x86_64 时间基准修复、TSC-deadline hrtimer 和
cyclictest/timerlat 观测模型。avatar-next 的相关历史说明见其
`docs/bugfix/X86_64_TIMEBASE_TSC_CALIBRATION_FIX.md`、
`driver/time/timer.c`、`kernel/time/hrtimer.c` 与
`kernel/rt/rt_latency.c`。

## 决策

1. **TSC 高精度时间基准：**
   - `include/time.h`/`kernel/time.c` 提供 `time_now_ns()`、TSC/频率换算和
     `time_highres_available()`；`arch/x86_64/time.c` 负责 CPUID 与 PIT
     标定。
   - BSP 启动时先试 CPUID.15H/16H，再退回 PIT channel 2 实测：
     只用 PIT 自己的 0x43/0x42 端口，通过 latch 读计数器，**不轮询 port
     0x61**。port 0x61 是南桥端口，缺少该实现的虚拟/真实平台上读到 0xff 会把
     TSC 评错约 1000 倍；这是 avatar-next 的记录在案问题。
   - 频率合理性区间为 50 MHz..10 GHz；低于/高于区间、PIT 计数不足或不可信
     时整条高精度路径退回 0，而不是采用可疑值。上限取 10 GHz 以保证
     `ticks % hz * 1e9` 的 64 位换算不溢出。
   - 没有 TSC 时 `time_now_ns()` 退化为 CPU0 的 1 kHz tick 粗时钟；该回退
     只用于诊断/兜底，性能测试要求高精度可用。
   - `arch_delay_us/ms` 在时间基准就绪后使用 TSC；PIT 的旧 port 0x61 等待
     仅作为 TSC 不可用时的启动兜底。

2. **LAPIC TSC-deadline one-shot 与周期回退：**
   - `time_init_bsp()` 之后，若 TSC 可用且 CPUID 报告 TSC-deadline
     （CPUID.01H:ECX[24]），BSP 不再做 LAPIC 计数器周期标定；各 CPU 的
     `timer_start()` 用 `lapic_timer_start_oneshot()` 配置 LVT，并通过
     `MSR_IA32_TSC_DEADLINE` 写入绝对 TSC deadline。
   - 否则保留原来的 PIT 标定 + 周期 1 kHz 模式。是否走 one-shot 是系统级
     决定（同样的 CPUID/TSC 结果），每个 CPU 在 `timer_start()` 时选择。
   - 每个 CPU 维护 `timer_next_tick_ns`：one-shot 模式只应在
     `min(下一个 1 kHz tick, 最早 hrtimer deadline)` 时产生中断。只由
     hrtimer 触发的中断不增加 `timer_ticks`，也不调用 `sched_tick()`；
     因为 tick 没有到期。tick 中断仍保持原有 1 kHz 记账和抢占语义。
   - IRQ 关闭时间过长时只记一次 tick 并把 `timer_next_tick_ns` 对齐到
     `now + 1ms`，不补跑一串 tick；这与原周期 timer 的“欠账不补”以及
     avatar hrtimer 的选择一致，避免长时间关中断后出现 tick 风暴。
   - timer ISR 仍不调度，只设置 `need_resched`；trap 返回路径才切换。

3. **hrtimer 高精度睡眠：**
   - `struct task` 增加 `hrtimer_deadline_ns`、`hrtimer_node` 和
     `timer_irq_latency_ns`；`struct cpu` 增加 `hrtimerq`。
   - `task_sleep_until_ns(deadline_ns)` 在本地 `rq_lock` 下把当前 task
     挂到 `cpu.hrtimerq` 并置 BLOCKED，然后 `task_block()`。timer ISR 在
     同一把 `rq_lock` 下过期 due 的 task，记录 deadline→ISR 延迟并唤醒。
   - 高精度队列独立于 tick 的 `sleepq`：wait queue/mutex 的 timeout 仍按
     tick；只有显式调用 `task_sleep_until_ns()` 的任务使用 hrtimer。
   - 一个仍带 active hrtimer deadline 的 BLOCKED 任务不会迁移：其 deadline
     在源 CPU 队列中。`sched_unblock()`/`task_set_affinity()` 在这种状态下
     强制源 CPU/拒绝改绑；`sched_wake_locked()` 负责取消 hrtimer 节点。
     这保持了 7c 的单任务单 CPU/单队列不变量，而不需要跨 CPU 搬 hrtimer
     队列。
   - 没有 one-shot 时，`task_sleep_until_ns()` 按 1 ms tick 向上取整并调用
     `task_sleep_ticks()`；不会假装有高精度。

4. **常开延迟观测：**
   - `include/latency.h`/`kernel/latency.c` 在 `struct cpu` 中维护每 CPU
     观测统计：
     - wake→run：`sched_wake_locked()` 在 off-CPU 唤醒时给
       `task.timing.wake_ns` 打时间戳，`sched_schedule()` 选中该 task 时结算并清零；
     - tick_gap：真实 1 kHz tick 的 TSC 间隔，慢 tick 是长 IRQ-off/长临界区
       的近似指示；
     - timer IRQ：hrtimer deadline 到 timer ISR 入口的延迟（同时写入
       task.timing.timer_irq_latency_ns）；
     - context switches：`sched_schedule()` 实际切换计数。
   - 统计只在本地 CPU 写，不做远端原子操作；开机即开启。当前没有
     `/proc` 或 tracefs 入口，task-lab 通过 `test-perf` 读取并打印。
   - 本轮不实现真实 IRQ-off/preempt-off 区间 trace（avatar 将其放在可选的
     `RT_IRQ_TRACE` R0.5 层)；tick_gap 只是近似。本阶段先提供不依赖特殊
     编译选项的低成本观测路径。
   - 没有用户态 syscall，因此没有 syscall 时长指标；内核 RT 线程的
     cyclictest 和 timerlat 已由 timer_irq + wake→run 拆分覆盖。

5. **基线性能测试：**
   - 新增 `tests/perf_selftest.c` 和 `make test-perf`：
     - fair main 任务钉 CPU0，用 `task_sleep_until_ns()` 做 1 ms 绝对周期；
     - 一个 fair hog 同钉 CPU0，RT 前基线就是普通公平调度下的唤醒延迟；
     - 100 轮 warmup + 2000 轮采样；记录 min/avg/p50/p99/p999/max、
       overruns、early、hog_iters；
     - 同时记录 timer IRQ 延迟和 scheduler 观测统计。
   - 只测 1 ms 绝对 deadline 和 CPU0 单核场景；多核、多 RT、IRQ 风暴等留到
     RT 阶段及之后。测试只要求环境具备 TSC-deadline；不具备时显式 panic，
     不用粗 tick 结果冒充高精度基线。

## 后果

- x86_64 KVM 上应看到 `time: tsc=... MHz source=pit` 和
  `timer: mode=tsc-deadline`；LAPIC 周期标定在 one-shot 路径跳过。
- tick 仍是 1 kHz，原有 fair 权重、定时器抢占和 tick-timeout 语义不变；
  hrtimer 只是增加对更早绝对 deadline 的支持。
- 高精度睡眠任务在 BLOCKED 期间不迁移；这是用“当前 CPU deadline 队列”
  换取简单和正确性。之后若需要可迁移的高精度睡眠，需要搬运 hrtimer 队列
  或让 timer 事件可重编程。
- 观测统计有热路径开销（wake/run、timer tick、每次切换）。它们是本阶段的
  产品特性；若要做开销对比，可另加编译期关闭开关。当前没有 IRQ-off /
  preempt-off 的真实 trace，不能把 tick_gap 当成严格的最大关中断时间。
- 本阶段不实现 RT class、优先级、FIFO/RR、rt_mutex 或优先级继承；它只
  建立后续阶段需要的时钟、事件和测量基础。

## 备选方案

- **只实现 TSC 时钟、不实现 one-shot/hrtimer：** 可测普通调度延迟，但没有
  绝对 deadline 事件/低延迟 RT 测试；本阶段把 one-shot 一起落地。
- **继续用周期 1 kHz timer 做所有事情：** 改动最小，但无法测 1 ms 内的
  唤醒精度，也无法在 RT 阶段做 cyclictest/timerlat。
- **timer ISR 中直接调度：** 会破坏“ISR 不调度、trap 返回切换”的既有契约，
  不采用。
- **在 timer ISR 中做超时/高精度任务的远端迁移：** 会破坏 timer 只取本地
  `rq_lock` 的锁序；当前把 active hrtimer 任务留在源 CPU。
- **立即引入 compile-time IRQ trace：** 更接近 avatar 的 R0.5，但会引入
  全局编译变体和额外开销；本阶段先提供 R0 级常开统计。

## 请重点审查

1. CPUID 优先、PIT latch 兜底的频率探测与 50 MHz..10 GHz 区间是否合理；
   10 GHz 上限是为 64 位换算留余量而收紧的。
2. one-shot 模式下 `min(tick, earliest hrtimer)` 的编程方式，以及错过的
   tick 不补跑、长时间关中断后重新对齐的取舍。
3. hrtimer 任务 BLOCKED 期间不迁移、取消时只从源 CPU 队列摘除的简化是否
   可接受；wait queue 超时仍按 tick 是否有问题。
4. 观测统计常开的开销是否可接受；是否要在 RT 前补上真实的 IRQ-off /
   preempt-off trace，还是把它作为 R0.5 后续项。
5. 基线使用一个 fair hog + 1 ms 绝对 deadline 是否足以作为 RT 的对照；
   是否需要同时保留无 hog 或更多负载的基线。
