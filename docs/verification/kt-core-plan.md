# kt core 形式化验证计划

状态：进行中。semaphore、completion、rwlock 和 scheduler/IRQ 初版 TLA+ 模型已完成并通过 TLC；semaphore/completion 的非阻塞 C 路径已有 CBMC harness 并通过。调度器锁/迁移/策略细节、时间模型和更多 CBMC harness 尚未完成。

## 1. 边界

验证对象是 `include/kt/` 和 `kernel/` 的可移植核心：

- 任务生命周期与任务池；
- 调度器、runqueue、迁移和 tick；
- spinlock/mutex/rt_mutex、waitqueue、completion、semaphore、rwlock；
- 时间、hrtimer 和定时器重编程。

以下内容先作为可信基础（TCB）或端口合同处理：

- `arch/`、`port/` 和上下文切换汇编；
- 中断控制器、LAPIC/GIC、硬件定时器；
- 编译器、C11 原子语义和宿主提供的 `kt_host_*`。

完整 refinement（抽象规范 → C → 二进制）不在当前阶段范围内。

## 2. 工具

- **TLA+ / TLC**：并发协议和状态机模型检查；
- **CBMC**：后续 C 有界模型检查（内存安全、断言、整数/指针行为）；
- **Frama-C / ACSL**：后续顺序 C 模块的功能契约；
- **GenMC / herd7**：后续 C11 原子和弱内存模型检查；
- **UPPAAL 或 TLA+ 时间扩展**：后续 timer/hrtimer 时间语义。

当前环境已经安装 JRE，并将 `tla2tools.jar` 放在：

```text
~/.local/share/formal-verification/tla2tools.jar
```

该 jar 不进入仓库；运行方式见 `verification/README.md`。

## 3. 属性清单

### 任务与生命周期

- 状态转换只发生在合法状态之间；
- 任务不会同时在两个队列中；
- `current` 必须是 RUNNING；
- 句柄 generation 不指向复用后的错误任务；
- join 只回收一次，回收前不会复用栈和槽位。

### 调度器

- 每个 CPU 只有一个 current；
- runqueue/current/next_task 一致；
- `rq_lock` 保护共享调度状态；
- 没有重复入队、丢失唤醒和非法迁移；
- RT 优先级、fair 权重和 idle 任务的约束。

### 同步原语

- semaphore 计数守恒、计数上限和成功获取计数一致性；
- completion 的计数、`all_done` 和唤醒守恒；
- rwlock 的 reader/writer 互斥、writer 优先和交接协议；
- waitqueue/mutex/rt_mutex 的等待者归属、唤醒和 PI 无环；
- IRQ 上下文不可阻塞，休眠锁只能在任务上下文使用。

### 时间与中断

- tick 和 hrtimer deadline 顺序；
- 不提前唤醒，不丢失 deadline；
- 任务迁移后 deadline 正确重基；
- IRQ 入口/退出不会破坏 `rq_lock`、`preempt_count` 和 current。

## 4. 工作包

### WP1：同步原语 TLA+

先覆盖新增的 completion/semaphore/rwlock，再覆盖 waitqueue/mutex/rt_mutex。

当前已完成三个初版模型：

- `verification/tla/Semaphore.tla`：`Tasks = {1,2,3}`、`MaxCount = 2`、`MaxUps = 4`。
  - 验证 `TypeOK`、`count + acquired = ups`、成功获取任务计数一致；
  - TLC：1363 states generated，437 distinct states，无错误；
  - TLC 首次运行发现原计划的 `CriticalBound`（并发 critical 数 \<= `MaxCount`）
    不成立：`MaxCount` 约束的是 semaphore 的剩余计数，不是并发 permit holder 数；
    该性质已移除。
- `verification/tla/Completion.tla`：`Tasks = {1,2,3}`、`MaxCompletes = 4`。
  - 验证 `done/by-all_done` 计数守恒、`complete_all` 后没有 waiting 任务、`allDone` 不被清除；
  - TLC：2270 states generated，809 distinct states，无错误。
- `verification/tla/RWLock.tla`：`Tasks = {1,2,3}`。
  - 验证 reader 计数、writer 槽位独占、reader/writer 互斥和直接交接状态；
  - TLC：292 states generated，123 distinct states，无错误。

这些模型都没有 timeout/signal 的确定性同 tick 竞争、严格公平性或 liveness 证明；
semaphore/completion 的 timer 事件是过度近似。rwlock 模型不含超时、递归、升级/降级
和 trylock。

### WP2：调度器 TLA+

当前已完成 `verification/tla/SchedulerIRQ.tla` 初版：

- 2 CPU、3 任务、固定亲和性；
- 每 CPU 的 current、runqueue、need_resched；
- Create/Dispatch/TimerIRQ/ReschedIPI/Preempt/Yield/Block/Wake/Exit 动作；
- 验证 current 为 RUNNING、READY 任务在 runqueue、current 不在 runqueue、无重复排队、
  固定亲和性、current 唯一；
- TLC：3665 states generated，480 distinct states，无错误。

尚未覆盖 `rq_lock`、迁移、idle、RT/fair、`preempt_count`、临界区内 IRQ 交错、
tick/hrtimer 和 liveness。下一阶段应先补锁/临界区模型，再做迁移和调度策略。

### WP3：C 级有界模型检查

为 `kernel/locking/*.c`、`kernel/task.c` 和调度器关键路径建立 CBMC harness：

- stub 端口/宿主函数；
- 小任务池、小 SMP、小 tick；
- 断言状态不变量和内存安全；
- 对自定义上下文切换和任意 IRQ 交错使用 TLA+ 抽象，不能指望 CBMC 完整模拟。

当前已完成 semaphore 和 completion 的非阻塞路径 harness：

- `verification/cbmc/sem_harness.c`
- `verification/cbmc/completion_harness.c`
- 公共 stubs：`verification/cbmc/stubs.c`
- 运行：`make verify-cbmc`，CBMC 5.95.1；
- 两个 harness 均 `VERIFICATION SUCCESSFUL`；
- 只验证无 waiter 的 try/up/complete/complete_all/try_wait 路径，不验证 blocking/wakeup
  （这些由 TLA+ 模型覆盖），也没有覆盖 rwlock、task.c 和调度器。

### WP4：弱内存与端口

用 GenMC/herd7 检查 atomic acquire/release、任务发布和 `need_resched` 的可见性；为端口/汇编定义明确的合同和 refinement 假设。

### WP5：定时与中断

用 TLA+ 离散 tick 或 UPPAAL 建模 timer/hrtimer 和中断交错，验证 deadline 和唤醒边界。

## 5. 当前结论

semaphore/completion/rwlock/scheduler-IRQ 的初版协议模型都已通过 TLC；
semaphore/completion 的非阻塞 C 路径也已通过 CBMC。验证仍停留在协议层和小范围
C 状态逻辑，尚无完整 C/asm refinement。TLC 首次运行发现并纠正了 semaphore 的
错误安全性质假设（`MaxCount` 不限制并发 permit holder 数）。下一步应补调度器
`rq_lock`/迁移/策略和临界区 IRQ 交错，扩展 rwlock 与 task/scheduler 的 CBMC
harness，并建立 timed/timer 模型。
