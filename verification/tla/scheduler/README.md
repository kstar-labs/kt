# Scheduler / IRQ TLA+ model

当前初版模型是 `verification/tla/SchedulerIRQ.tla`，配置为
`SchedulerIRQ.cfg`（2 CPU、3 任务）。

## 当前覆盖

- 每个 CPU 的 `current`、runqueue、`need_resched`；
- 固定亲和性，任务只能进入对应 CPU 的 runqueue；
- 任务状态：NEW/READY/RUNNING/BLOCKED/DEAD；
- 动作：Create、Dispatch、TimerIRQ、ReschedIPI、Preempt、YieldCurrent、
  BlockCurrent、Wake、ExitCurrent；
- 验证 current 为 RUNNING、READY 任务在 runqueue、current 不在 runqueue、
  无重复排队、固定亲和性和 current 唯一性；
- TLC：2 CPU / 3 任务，3665 states generated，480 distinct states，无错误。

## 尚未覆盖

- `rq_lock` 的锁获取/释放和临界区内 IRQ 交错；
- 任务迁移、idle 任务、load balancing；
- fair/RT 优先级、时间片和 vruntime；
- `preempt_count`、trap-return 细节和 context-switch 汇编；
- tick/hrtimer deadline 与 timeout；
- liveness、公平性和 starvation；
- IPI 交付时序。

这些应作为后续独立模型或 refinement 工作，不能从当前初版模型外推。
