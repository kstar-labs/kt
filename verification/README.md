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
- rwlock：reader 计数一致、writer 独占、reader/writer 互斥、writer 直接交接状态。

semaphore/completion 的 timer 事件可以对任意 waiting/ready 任务发生，是过度近似；
安全属性在该近似下成立。rwlock 模型不含超时、递归、升级/降级或 trylock。

## CBMC

semaphore/completion 的非阻塞路径已有 CBMC harness：

```sh
make verify-cbmc
```

说明和限制见 [cbmc/README.md](cbmc/README.md)。当前两个 harness 均为
`VERIFICATION SUCCESSFUL`。

## 下一步

- scheduler / runqueue / rq_lock / IRQ 状态机（结构见
  [tla/scheduler/README.md](tla/scheduler/README.md)）
- rwlock CBMC harness
- timed/timer model
