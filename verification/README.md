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
  不重复排队、固定亲和性、IRQ 只设置 `need_resched`、抢占和 block/wake 状态转换。

semaphore/completion 的 timer 事件可以对任意 waiting/ready 任务发生，是过度近似；
安全属性在该近似下成立。rwlock 模型不含超时、递归、升级/降级或 trylock。
scheduler/IRQ 初版模型固定亲和性，不含 `rq_lock`、迁移、idle 任务、RT/fair 策略、
tick deadline 和 liveness；IRQ 是独立原子动作，尚未建模临界区内的中断交错。

## CBMC

semaphore/completion 的非阻塞路径已有 CBMC harness：

```sh
make verify-cbmc
```

说明和限制见 [cbmc/README.md](cbmc/README.md)。当前两个 harness 均为
`VERIFICATION SUCCESSFUL`。

## 下一步

- scheduler 的 `rq_lock`、迁移、idle、RT/fair 和 critical-section IRQ 交错
- rwlock、task 和 scheduler 的 CBMC harness
- timed/timer model
