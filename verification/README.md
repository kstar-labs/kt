# kt formal verification

## 目录

```text
verification/
  tla/      TLA+ models and TLC configurations
```

当前模型：

- `verification/tla/Semaphore.tla`
- `verification/tla/Semaphore.cfg`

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

当前模型验证 semaphore 的计数不变量、计数上限和成功获取计数一致性。模型是过度近似：timer 事件可以对任意 waiting/ready 任务发生，安全属性在该近似下成立。

## 下一步

- `Completion.tla`、`RWLock.tla`
- scheduler / runqueue / rq_lock / IRQ 状态机
- CBMC harness
- timed/timer model
