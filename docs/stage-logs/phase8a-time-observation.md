# 阶段 8a：高精度时间基准、hrtimer 与延迟观测

- 日期：2026-12-15
- tag：`phase8a-complete`
- 前提：`phase7-complete`（fair/idle、SMP 唤醒、迁移与 idle pull）
- 范围：RT 前置的 TSC 时钟、LAPIC TSC-deadline one-shot、hrtimer
  高精度睡眠、常开延迟观测和 fair 性能基线
- 协作说明：按用户要求，在实现 RT 之前先做“观测路径 + 当前性能测试”，
  参考 avatar-next 的高精度时间基准、hrtimer 和 cyclictest/timerlat 观测模型。
- 后续更新：阶段 8（ADR 0013）把 tick 是否置 `need_resched` 改为由
  `sched_class.tick()` 返回值决定；fair/idle 仍返回 true，RT FIFO/部分 RR
  的行为见阶段 8 日志。本日志是阶段 8a 当时的行为快照。

## 实现

- `include/time.h`、`kernel/time.c`、`arch/x86_64/time.c`
  - TSC 频率探测：CPUID.15H/16H 优先，失败后用 PIT channel 2 latch 实测；
  - 只用 0x43/0x42 端口，不轮询 port 0x61；频率区间 50 MHz..10 GHz，
    不可信时整个高精度路径退回 0；
  - `time_now_ns()`、`time_now_tsc()`、`time_tsc_to_ns()`、
    `time_ns_to_tsc()`、`time_highres_available()`；
  - 无 TSC 时退化为 CPU0 的 1 kHz tick 粗时钟。
- `include/arch/x86_64/cpu.h`、`arch/x86_64/delay.c`
  - 增加 `arch_read_tsc()`；
  - 时间基准就绪后 `arch_delay_us/ms` 使用 TSC 等待；PIT 旧路径仅保留为
    TSC 不可用时的启动兜底。
- `include/arch/x86_64/msr.h`、`include/lapic.h`、`arch/x86_64/lapic.c`
  - 增加 `MSR_IA32_TSC_DEADLINE`；
  - 增加 `lapic_timer_start_oneshot()` 和 `lapic_timer_arm_tsc()`；
  - 保留周期模式；TSC-deadline 可用时 BSP 跳过 LAPIC 周期标定。
- `include/timer.h`、`kernel/timer.c`
  - `timer_start()` 选择 one-shot 或周期模式；
  - 每个 CPU 维护 `timer_next_tick_ns`，按
    `min(next tick, earliest hrtimer)` 编程；
  - `timer_interrupt()` 区分真实 tick 与 hrtimer-only 事件；只有 tick 才
    增加 `timer_ticks` 并调用 `task_sleep_tick()`/`sched_tick()`；
  - 长关中断后不补跑 tick，只对齐到 `now + 1ms`；
  - ISR 仍不调度，只设置 `need_resched`，由 trap 返回路径切换。
- `include/hrtimer.h`、`kernel/hrtimer.c`
  - 每 CPU `hrtimerq`，任务字段 `hrtimer_deadline_ns`/`hrtimer_node`/
    `timer_irq_latency_ns`；
  - `task_sleep_until_ns()` 阻塞到绝对时间；timer ISR 过期 due 任务并唤醒；
  - 记录 deadline→ISR 的 `timer_irq_latency_ns`；
  - 活跃 hrtimer 任务不跨 CPU 迁移；`sched_wake_locked()` 取消节点；
  - 没有 one-shot 时按 tick 向上取整并退回 `task_sleep_ticks()`。
- `include/latency.h`、`kernel/latency.c`
  - 每 CPU 常开观测：
    - wake→run：off-CPU 唤醒时记录 `task.wake_ns`，调度器选中时结算；
    - tick_gap：真实 1 kHz tick 的 TSC 间隔；
    - timer IRQ：hrtimer deadline 到 ISR 入口；
    - switches：实际上下文切换次数；
  - `latency_reset_current()` 用于测量窗口重置。
- `kernel/sched.c`、`kernel/task.c`、`kernel/cpu.c`
  - 调度器在切换点调用 wake→run 结算并增加 switch 计数；
  - task 初始化/清理增加 hrtimer 字段；
  - `sched_init()` 初始化 hrtimer 队列；
  - 活跃 hrtimer 任务加入迁移保护（`sched_unblock`/`task_set_affinity`/
    idle pull victim）。
- `tests/perf_selftest.c`、`include/selftest.h`、`kernel/main.c`、`Makefile`
  - 新 token `selftest=perf`，`test-perf`；
  - fair main + fair hog 钉 CPU0，1 ms 绝对 deadline，100 warmup + 2000
    samples；每个样本同时记录总唤醒延迟和 timer IRQ 延迟；
  - 打印时钟、总延迟分布、timer IRQ 分布、wake/tick/switch 观测；
  - perf 测试按“CPU0-only selftest”处理，AP 保持 direct idle，减少干扰。

## 验证

最终代码在 `make clean` 后重新构建：

- `make test-phase7`：10/10 PASS；
- `make test-matrix`：阶段 1a SMP=1/2/4 3/3 PASS；
- `make test-phase2`、`phase3`、`phase4`、`phase5`、`phase6`：全部 PASS；
- `make test-perf SMP=1` 与 `SMP=4`：均 PASS；
- 合计 20 次 QEMU 启动全部 `RESULT: PASS`，无 `PANIC:`/`TEST FAIL`；
- `time: tsc=2415..2417 MHz source=pit`，`timer: mode=tsc-deadline`；
- 额外重复运行 `test-perf` SMP=1/SMP=4 各 3 次，均 PASS。

最终 clean 回归保存的基线（QEMU q35/KVM，SMP=1，1 ms 周期，1 个 fair hog）：

```text
perf: class=fair period=1000000 warmup=100 samples=2000 \
  min=1873 avg=2721 p50=2078 p99=12497 p999=148934 max=152006 \
  overruns=0 early=0 hog_iters=7471066402
perf: timerirq samples=2000 min=525 avg=1184 p99=8256 max=150624
perf: observe wake_n=2000 wake_min=1203 wake_avg=1347 wake_max=13915 \
  tick_n=2003 tick_avg=999999 tick_max=1211830 switches=4004
```

同一次 clean 回归的 SMP=4：

```text
perf: class=fair period=1000000 warmup=100 samples=2000 \
  min=1872 avg=2461 p50=2094 p99=9439 p999=78034 max=92213 \
  overruns=0 early=0 hog_iters=7332879227
perf: timerirq samples=2000 min=305 avg=913 p99=5895 max=90732
perf: observe wake_n=2000 wake_min=1207 wake_avg=1351 wake_max=17274 \
  tick_n=2003 tick_avg=999999 tick_max=1403761 switches=4004
```

多次运行时 p50 约 1.9–2.1 µs，p99 约 8–18 µs，p999 约 78–149 µs，
max 约 92–152 µs；p999/max 受 QEMU/KVM 宿主调度抖动影响明显。所有测试
`overruns=0`、`early=0`，`hog_iters` 约 7.0–8.0×10^9（存在且持续运行）。
timer IRQ 的尾部和总延迟尾部基本一致，说明在这个“单个 fair hog”场景里
主要尾部来自 timer 中断到达/宿主抖动，而不是唤醒后的调度路径。

串口快照：

- `docs/logs/phase8a-perf-fair-smp1.log`
- `docs/logs/phase8a-perf-fair-smp4.log`

## 失败、修复与自查

- 没有运行期功能失败；TSC/PIT 标定第一次就在 QEMU/KVM 上得到
  2415–2417 MHz，PIT latch 路径可用。
- 编译期修正两处：
  - `console_printf` 的 64 位格式需用 `%llu` 并显式转换；
  - 测试里的原子字段不能是 `volatile` 指针，改为普通 `uint32_t` 配原子 API。
- 自查确认：one-shot 事件不能伪造 tick；只有真实 tick 才增加 `timer_ticks`
  和调用 `sched_tick()`，避免 hrtimer 事件破坏 fair 权重/超时语义。
- 自查确认：`task_sleep_until_ns()` 与 tick sleepq 互斥，hrtimer active 任务
  在 BLOCKED 期间不会被迁移；`sched_wake_locked()` 取消 hrtimer 节点。
- 当前没有真实 IRQ-off/preempt-off 区间 trace（avatar 的 R0.5 可选层）；
  tick_gap 只能做近似，不能宣称最大关中断时间。若要把锁临界区也纳入 RT
  门禁，需要在 RT 之前补这一层。

## 观察

- TSC 标定成功使任务调度延迟和 timer IRQ 延迟可分离到亚微秒级；`time_now_ns`
  在 timer ISR 和 scheduler 里都可安全读取。
- 1 kHz tick 的 `tick_gap_avg` 为 999999–1000000 ns，说明 one-shot 下 tick
  间隔正确；偶发 max >1 ms 主要来自关中断/宿主抖动。
- 当前实验的 fair 唤醒路径并非主要瓶颈：在只有一个 fair hog 时，wake→run
  约 1.2–1.4 µs，timer IRQ + 调度尾部共同决定 p999/max。RT 阶段需要在
  更多 fair 负载、不同优先级和多 RT 任务下比较。
- hrtimer wake 没有让任务在 deadline 前提前唤醒；2000 个样本 early=0。
- 观察统计是常开的，会进入 wake/run/tick/switch 热路径；基线数字包含该开销。

## 请重点审查

1. CPUID 优先、PIT latch 兜底、50 MHz..10 GHz 合理性区间和无 TSC 粗回退；
2. one-shot 下 `min(tick, earliest hrtimer)`、错过 tick 不补跑的对齐方式；
3. hrtimer 任务 BLOCKED 期间不迁移、wait queue 超时仍按 tick 的取舍；
4. 基线使用一个 fair hog 是否足以作为 RT 对照；是否要保留无 hog/多 hog
   的基线；
5. 是否需要把真实 IRQ-off/preempt-off trace 提到 RT 实现之前（当前只有
   tick_gap 近似）；这会影响“锁模型”侧的最大延迟结论。
