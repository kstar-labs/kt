# Scheduler / IRQ TLA+ model

当前初版模型是 `verification/tla/SchedulerIRQ.tla`，配置为
`SchedulerIRQ.cfg`（2 CPU、3 任务）。

## 当前覆盖

- 每个 CPU 的 `current`、runqueue、`need_resched`、`rq_lock` 和本地 `irq_disabled`；
- 固定亲和性，任务只能进入对应 CPU 的 runqueue；
- 锁获取/释放保存并恢复本地 IRQ 状态；调度器状态动作要求持有 `rq_lock` 且本地
  中断关闭；
- `TimerIRQ`/`ReschedIPI` 只在本 CPU 中断使能时设置 `need_resched`；
- 验证 `rq_lock` 持有 implies 本地 IRQ 关闭；
- 任务状态：NEW/READY/RUNNING/BLOCKED/DEAD；
- 动作：Create、Dispatch、TimerIRQ、ReschedIPI、Preempt、YieldCurrent、
  BlockCurrent、Wake、ExitCurrent；
- 验证 current 为 RUNNING、READY 任务在 runqueue、current 不在 runqueue、
  无重复排队、固定亲和性和 current 唯一性；
- TLC：2 CPU / 3 任务，11169 states generated，1920 distinct states，无错误。

## 关联模型

`verification/tla/SchedulerLocks.tla` 单独覆盖远端 CPU 持有本地 `rq_lock`、IRQ
handler 等待取锁、CPU-pair 锁序和两 CPU 等待环。

`verification/tla/SchedulerCombined.tla` 进一步把锁/IRQ handler 与任务
current/runqueue/state 结合，支持远端 CreateBy/WakeBy 和本地调度动作。

`verification/tla/SchedulerClasses.tla` 覆盖 RT/fair/idle class 的优先级和 vruntime
选择；`verification/tla/LoadBalance.tla` 覆盖 unpinned placement、idle pull 和
RT/pinned/hrtimer 不迁移约束。

## 尚未覆盖

- 远端锁模型与完整任务状态的联合；
- 任务迁移、idle 任务、load balancing；
- fair/RT 优先级、时间片和 vruntime；
- `preempt_count`、trap-return 细节和 context-switch 汇编；
- tick/hrtimer deadline 与 timeout；
- liveness、公平性和 starvation；
- IPI 交付时序。

这些应作为后续独立模型或 refinement 工作，不能从当前初版模型外推。
