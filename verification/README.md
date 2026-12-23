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
- `verification/tla/Timers.tla` / `Timers.cfg`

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
- timers：硬件 timer 始终 arm 到最早事件、不提前完成 hrtimer、等待 hrtimer
  的 deadline 有效且 `armed <= deadline`。

semaphore/completion 的 timer 事件可以对任意 waiting/ready 任务发生，是过度近似；
安全属性在该近似下成立。rwlock 模型不含超时、递归、升级/降级或 trylock。
scheduler/IRQ 模型包含本 CPU 的 `rq_lock` 和本地关中断，但没有建模远端 CPU
持有本地锁、IRQ handler 取锁等待、迁移、idle、RT/fair、`preempt_count` 和
liveness；timer 模型是单 CPU，且没有迁移后的 deadline 重基和 liveness。

## CBMC

五个 harness：

```sh
make verify-cbmc
```

当前五个 harness 均为 `VERIFICATION SUCCESSFUL`，启用 unwinding assertions。
说明和限制见 [cbmc/README.md](cbmc/README.md)。

## Refinement

TLA+ → C → 汇编/端口的 refinement 目前只有计划，不是证明。见
[refinement-plan.md](../docs/verification/refinement-plan.md)。

## 下一步

- scheduler 远端 `rq_lock`、IRQ handler 取锁等待、迁移、idle、RT/fair
- CBMC 的 blocking/wakeup/timeout、task create/join/exit 和 schedule 路径
- timer 多 CPU、迁移重基和与调度器锁的联合模型
- refinement 的状态映射、端口/汇编合同和工具路线
