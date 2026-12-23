# kt core 形式化验证计划

状态：进行中。semaphore、completion、rwlock、scheduler/IRQ 和 timers 初版 TLA+ 模型已完成并通过 TLC；semaphore/completion/rwlock/task/scheduler 的 CBMC harness 已完成并通过。调度器远端锁/迁移/策略细节、完整 blocking/join CBMC 和完整 refinement 尚未完成。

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
- **CBMC**：C 有界模型检查（已用于 semaphore/completion/rwlock/task/scheduler 的 harness）；
- **Frama-C / ACSL**：后续顺序 C 模块的功能契约；
- **GenMC / herd7**：后续 C11 原子和弱内存模型检查；
- **TLA+ 时间模型**：已用于 `Timers.tla` 的 tick/hrtimer 语义；UPPAAL 仍可作为后续对照。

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

当前 `verification/tla/SchedulerIRQ.tla` 已加入 `rq_lock` 和本地 IRQ 状态：

- 2 CPU、3 任务、固定亲和性；
- 每 CPU 的 current、runqueue、need_resched、`rq_lock`、本地 `irq_disabled`；
- 锁获取/释放保存并恢复本地 IRQ 状态；
- 调度器状态动作要求持有对应 `rq_lock` 且本地中断关闭；
- `TimerIRQ`/`ReschedIPI` 只在本 CPU 中断使能时允许设置 `need_resched`；
- 验证 `rq_lock` 持有 implies 本地 IRQ 关闭，以及 current/runqueue/亲和性不变量；
- TLC：11169 states generated，1920 distinct states，无错误。

尚未覆盖远端 CPU 持有本地 `rq_lock`、IRQ handler 取锁等待、迁移、idle、RT/fair、
`preempt_count`、tick/hrtimer 和 liveness。下一阶段应先补远端锁竞争/锁序，再做迁移
和调度策略。

### WP3：C 级有界模型检查

为 `kernel/locking/*.c`、`kernel/task.c` 和调度器关键路径建立 CBMC harness：

- stub 端口/宿主函数；
- 小任务池、小 SMP、小 tick；
- 断言状态不变量和内存安全；
- 对自定义上下文切换和任意 IRQ 交错使用 TLA+ 抽象，不能指望 CBMC 完整模拟。

当前已完成五个 bounded harness：

- `verification/cbmc/sem_harness.c`
- `verification/cbmc/completion_harness.c`
- `verification/cbmc/rwlock_harness.c`
- `verification/cbmc/task_harness.c`
- `verification/cbmc/scheduler_harness.c`
- 公共 stubs：`verification/cbmc/stubs.c`；调度器 stubs：`verification/cbmc/sched_stubs.c`
- 运行：`make verify-cbmc`，CBMC 5.95.1；
- 五个 harness 均 `VERIFICATION SUCCESSFUL`；
- 所有 harness 启用 unwinding assertions；scheduler harness 使用 `--unwind 128`
  覆盖 `kt_sched_init()` 的 100 个 RT 优先级循环；
- semaphore/completion/rwlock 只验证无 waiter 的非阻塞路径；
- task harness 只验证 storage 配置、句柄 generation 和 canary，不验证 create/join/exit；
- scheduler harness 只验证 init/current/resched/tick/kick 和 CPU-pair 锁序，不验证
  enqueue/schedule/unblock 和 context switch；
- blocking/wakeup/timeout、PI、完整任务生命周期和调度器全路径仍由 TLA+ 或后续
  CBMC 工作覆盖。

### WP4：弱内存与端口

用 GenMC/herd7 检查 atomic acquire/release、任务发布和 `need_resched` 的可见性；为端口/汇编定义明确的合同和 refinement 假设。

### WP5：定时与中断

当前已完成 `verification/tla/Timers.tla` 单 CPU 时间模型：

- `now`、`nextTick`、`armed`、`tickCount`、任务 hrtimer deadline 和 waiting 状态；
- `Advance` 允许任意时间推进（含长时间关中断后的迟到 ISR）；
- `SetHrtimer`/`CancelHrtimer`/`Fire`；
- 验证硬件 timer 始终 arm 到最早事件、非 waiting 任务不会提前完成、
  每个等待 hrtimer 的 deadline 大于 0 且 `armed <= deadline`；
- TLC：5629 states generated，1322 distinct states，无错误。

尚未覆盖多 CPU、任务迁移后的 deadline 重基、hrtimer 队列链表、精确 tick/hrtimer
周期硬件行为、中断交错和 liveness。下一步应加入多 CPU/迁移/重基和 timer 中断与
调度器锁的联合模型。

### WP6：TLA+ → C → 汇编/端口 refinement

当前只有计划和边界，未完成机械化的 refinement 证明。详见
`docs/verification/refinement-plan.md`：

- 定义状态抽象映射和动作细化 obligation；
- 明确 `rq_lock`、本地关中断、锁序、原子发布和端口/汇编 TCB；
- CBMC harness 目前只提供 bounded C 级支持，不能替代 refinement；
- 完整 C/asm refinement 仍需 Frama-C/ACSL、CBMC、GenMC/herd7 或 TLAPS 等工具
  以及端口合同。

## 5. 当前结论

semaphore/completion/rwlock/scheduler-IRQ/timers 的初版协议模型都已通过 TLC；
五个 CBMC harness 也通过。验证仍停留在协议层和小范围 C 状态逻辑，没有完整的
blocking/wakeup、任务生命周期、调度器全路径、弱内存或 C/asm refinement。
TLC 首次运行发现并纠正了 semaphore 的错误安全性质假设（`MaxCount` 不限制并发
permit holder 数）。下一步应补调度器远端 rq_lock/IRQ handler 竞争、迁移和策略，
扩展 CBMC 的 blocking/join/schedule 路径，并执行 refinement plan 中的状态映射和
端口合同工作。
