# kt formal verification

## 目录

```text
verification/
  tla/      TLA+ models and TLC configurations
  cbmc/     CBMC harnesses and stubs
```

当前模型：

- `verification/tla/Semaphore.tla` / `Semaphore.cfg`
- `verification/tla/Completion.tla` / `Completion.cfg`
- `verification/tla/RWLock.tla` / `RWLock.cfg`
- `verification/tla/SchedulerIRQ.tla` / `SchedulerIRQ.cfg`
- `verification/tla/SchedulerLocks.tla` / `SchedulerLocks.cfg`
- `verification/tla/SchedulerCombined.tla` / `SchedulerCombined.cfg`
- `verification/tla/TaskLifecycle.tla` / `TaskLifecycle.cfg`
- `verification/tla/SchedulerClasses.tla` / `SchedulerClasses.cfg`
- `verification/tla/LoadBalance.tla` / `LoadBalance.cfg`
- `verification/tla/Spinlock.tla` / `Spinlock.cfg`
- `verification/tla/WaitQueue.tla` / `WaitQueue.cfg`
- `verification/tla/Mutex.tla` / `Mutex.cfg`
- `verification/tla/RTMutex.tla` / `RTMutex.cfg`
- `verification/tla/Timers.tla` / `Timers.cfg`
- `verification/tla/TimerMigration.tla` / `TimerMigration.cfg`

## 运行

需要 Java 和 `tla2tools.jar`。本环境中的 jar 位于：

```text
~/.local/share/formal-verification/tla2tools.jar
```

在 kt 仓库根目录执行：

```sh
make verify-tla
```

或直接运行：

```sh
cd verification/tla
java -cp ~/.local/share/formal-verification/tla2tools.jar \
  tlc2.TLC -config Semaphore.cfg -metadir /tmp/kt-tlc-states Semaphore.tla
```

当前模型分别验证：

- semaphore：计数守恒、计数上限、成功获取计数一致；
- completion：`done` 计数守恒、`complete_all` 后不再有 waiting 任务、`all_done` 持久；
- rwlock：reader 计数一致、writer 独占、reader/writer 互斥、writer 直接交接状态；
- scheduler/IRQ：current 为 RUNNING、READY 在 runqueue、current 不在 runqueue、
  不重复排队、固定亲和性、`rq_lock` 持有 implies 本地 IRQ 关闭、IRQ 只设置
  `need_resched`、抢占和 block/wake 状态转换；
- scheduler locks：远端 CPU 持有本地 `rq_lock`、IRQ handler 等待取锁、CPU-pair
  锁按编号升序、waiting/held 锁顺序和两 CPU 等待环不存在；
- scheduler combined：把上述锁/IRQ handler 状态与任务 current/runqueue/state
  结合，支持本地/远端 CreateBy/WakeBy、本地调度动作和 IRQ tick 设置
  `need_resched`；
- task lifecycle：NEW/READY/RUNNING/BLOCKED/DEAD、create/enqueue/dispatch/block/wake、
  exit-dead 与 exit.done 分离、join claim/release 和 generation/slot 复用；
- scheduler classes：RT 优先级、fair vruntime/权重、RR slice、RT/fair/idle 选择及
  current 类优先级；
- load balance：unpinned fair 放置/迁移、idle pull、RT/pinned/hrtimer 不迁移约束；
- timers：硬件 timer 始终 arm 到最早事件、不提前完成 hrtimer、等待 hrtimer
  的 deadline 有效且 `armed <= deadline`；
- timer migration：tick deadline 按 CPU tick 域重基时保持绝对唤醒 tick，
  hrtimer 任务在等待期间不被迁移；
- spinlock：plain/irq 获取、spin/holding、preempt/IRQ save-restore、互斥；
- waitqueue：条件重查、signal-one/all、timeout stale node 清理；
- mutex：owner/FIFO waiters、非递归、block/unlock/wake；
- rt_mutex：等待队列、优先级继承、最高优先级直接交接、无环等待图假设。

semaphore/completion 的 timer 事件可以对任意 waiting/ready 任务发生，是过度近似；
安全属性在该近似下成立。rwlock 模型不含超时、递归、升级/降级或 trylock。
`SchedulerLocks` 建模远端锁/IRQ handler 竞争和锁序；`SchedulerCombined` 把这两类
状态与任务 current/runqueue/state 结合，支持远端 CreateBy/WakeBy 和本地调度动作。
它们仍是 2 CPU 抽象模型，不含迁移、idle、RT/fair、`preempt_count` 和 liveness。
timers 模型是单 CPU；`TimerMigration` 单独建模两个 CPU 的 tick 域和重基，但
不含 hrtimer 链表、硬件 timer 和 liveness。

## CBMC

十五个 harness：

```sh
make verify-cbmc
```

当前十五个 harness 均为 `VERIFICATION SUCCESSFUL`，启用 unwinding assertions。
说明和限制见 [cbmc/README.md](cbmc/README.md)。

## Refinement

TLA+ → C → 汇编/端口的 refinement 目前只有计划、映射、bounded C 证据和
[mutex](../docs/verification/mutex-simulation-proof.md) /
[spinlock](../docs/verification/spinlock-simulation-proof.md) 两个人工 simulation proof
试点，不是机器检查的完整证明。总体见
[refinement-plan.md](../docs/verification/refinement-plan.md) 和
[lock-c-refinement.md](../docs/verification/lock-c-refinement.md)。

## 下一步

- CBMC 的 timeout/PI/rt_mutex 深路径和更多弱内存路径
- idle、完整 scheduler combined 策略/扫描与真实 class/context-switch 语义
- hrtimer 队列、硬件 timer 和 timer/migration 的联合模型
- 锁栈的 Frama-C/ACSL 或 simulation proof 试点
- 端口/汇编合同和 C/asm refinement
