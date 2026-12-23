# kt TLA+ → C → 汇编/端口 refinement 计划

状态：**计划，不是已完成的证明**。当前仓库有十五个 TLA+ 模型和十五个 CBMC harness，
但它们还不是 TLA+ 规范到 C 实现的 refinement 证明，也没有从 C 到汇编/端口的
machine-checked refinement。

## 1. 目标分层

```text
TLA+ 规范
   │  refinement / abstraction mapping
   ▼
C 实现（kernel/ include/）
   │  compiler + calling convention + atomics + 汇编/端口
   ▼
机器代码 / 硬件
```

当前已经完成的是第一层模型和第二层小范围的有界检查；第三层仍作为 TCB 或端口
合同处理。

## 2. 现有模型与 C 代码的初步对应

| 模型 | 对应 C 代码 | 当前抽象边界 |
|---|---|---|
| `Semaphore.tla` | `kernel/locking/sem.c` | count、waiters、wake/ready、timeout 唤醒；不建模具体链表节点和 spinlock 内部 |
| `Completion.tla` | `kernel/locking/completion.c` | done/all_done、waiter/ready、complete_all |
| `RWLock.tla` | `kernel/locking/rwlock.c` | reader/writer、writer 优先、直接交接；不含 trylock/timeout |
| `SchedulerIRQ.tla` | `kernel/sched/sched.c`、`kernel/task.c` 部分路径 | current/runq/need_resched、固定亲和性、本 CPU rq_lock；不含迁移/idle/RT/fair |
| `SchedulerLocks.tla` | `kt_sched_lock_cpu_pair()`、`kt_sched_unlock_cpu_pair()` 和 IRQ 路径 | 远端 rq_lock owner、IRQ handler 等待、pair 锁顺序；2 CPU 抽象 |
| `SchedulerCombined.tla` | `sched.c`、`task.c` 和锁/IRQ 路径的联合 | 远端 CreateBy/WakeBy、本地调度动作、current/runqueue/state 与锁/IRQ 结合；2 CPU/2 任务 |
| `TaskLifecycle.tla` | `task.c` 的 create/enqueue/exit/join/slot 回收 | bit 槽/generation、DEAD/exit.done、join claim/release；不建模真实栈/调度切换 |
| `SchedulerClasses.tla` | `sched_fair.c`、`sched_rt.c`、`sched_idle.c` | RT/fair/idle 选择、vruntime 权重、RR slice；单 CPU |
| `LoadBalance.tla` | `sched_balance.c` 的 placement/migration | unpinned fair 放置、idle pull、RT/pinned/hrtimer 不迁移；2 CPU |
| `Spinlock.tla` | `spinlock.c` | lock word、spin/holding、plain/irq 模式、preempt/IRQ；C 级 bounded harness |
| `WaitQueue.tla` | `waitqueue.c` | cond、waiters、stale timeout node、signal one/all；C 级 bounded harness |
| `Mutex.tla` | `mutex.c` | owner、FIFO waiters、block/unlock；C 级 bounded harness |
| `RTMutex.tla` | `mutex_rt.c` | owner/waiters/blocked_on、PI 继承、直接交接；C 级二级 PI 链 harness |
| `Timers.tla` | `kernel/time/timer.c`、`hrtimer.c` 及 `kt_task_sleep_*` | tick/nextTick/armed/hrtimer deadline；单 CPU、无迁移重基、无 liveness |
| `TimerMigration.tla` | `kt_task_set_affinity()` 的 tick deadline 重基 | 每 CPU tick 域偏移、absolute/local deadline、hrtimer 不可迁移 |

CBMC harness 当前只检查非阻塞或初始化/句柄/基本调度路径，不能替代上述抽象映射。

## 3. Refinement obligations

### R1：状态抽象映射

为每份模型定义从 C 状态到 TLA+ 状态的映射，例如：

- semaphore：`sem.count`、`sem.waiters`、任务 `state`、`wait.deadline_ticks`；
- completion：`done`、`all_done`、waiters；
- rwlock：`readers`、`writer`、`writer_handoff`、两个 waiter 链表；
- scheduler：`cpu->current`、`cpu->runq`、`cpu->need_resched`、任务 state/affinity/on_rq；
- timers：`time_cpu->timer_ticks`、`timer_next_tick_ns`、`timer_armed_deadline_ns`、
  hrtimer 队列和任务 deadline。

映射必须解释 spinlock、链表和调度类等实现细节为抽象状态或 stuttering。

### R2：动作细化

每个 C 原子步骤必须对应模型的某个 action 或 stuttering step。重点检查：

- `trydown`/`down`/`down_timeout` 与 `DownAvailable`/`DownBlock`/`Timeout`；
- `kt_sem_up` 与 `UpWake`/`UpNoWait`；
- `complete`/`complete_all`/`wait`/`wait_timeout` 与 completion actions；
- `rwlock_read_*`、`rwlock_write_*` 与 reader/writer/handoff actions；
- scheduler 的 enqueue/wake/tick/schedule/block/exit 与 scheduler actions；
- `kt_timer_interrupt`、hrtimer expiry/rearm 与 `Fire`/`SetHrtimer`/`CancelHrtimer`。

### R3：原子性和中断

必须证明或明确假设：

- `rq_lock` 保护 scheduler 共享字段，且本地 IRQ 在该锁持有期间关闭；
- 等待队列锁、条件锁和 `rq_lock` 的锁序；
- IRQ 处理不会在持锁 CPU 上重入临界区；
- 上下文切换发生在 rq_lock 释放后；
- `need_resched` 的 release/acquire 可见性；
- 远端 CPU 获取目标 rq_lock 的锁序和死锁自由性。

### R4：环境/端口合同

以下作为 TCB 或独立合同：

- `arch/x86_64`、`arch/aarch64` 的 trap 入口/出口和上下文切换；
- timer arm、one-shot/periodic 模式、IRQ controller；
- `kt_port_this_cpu`、IPI、栈和任务 bootstrap；
- 编译器的对齐、原子、内存模型和调用约定；
- `kt_host_panic`/日志/latency 钩子。

### R5：不变量保持

对每个模型的安全性质，证明 C 转移保持对应抽象不变量，并证明模型检查覆盖了
所有环境交错；必要时增加 machine-checked refinement 或带断言的 instrumentation。

### R6：活性

当前模型只做安全性质。后续若需要调度公平性、无饥饿、timer eventual expiry，
需单独建立 fairness/liveness 假设并证明；不能从当前结果外推。

## 4. 工具路线

- **CBMC**：继续扩展 timeout/PI/rt_mutex 的深路径和更多调度器 class 语义；
  lock、task lifecycle、join/block/exit、scheduler enqueue/schedule 已有 bounded harness；
- **人工 simulation proof**：已完成 `Mutex.tla` → `mutex.c` 试点文档
  [mutex-simulation-proof.md](mutex-simulation-proof.md)，以及作为内部锁 lemma 的
  [spinlock-simulation-proof.md](spinlock-simulation-proof.md)；
- **Frama-C/ACSL**：对顺序 C 模块写函数契约，验证局部状态机和边界；
- **GenMC/herd7**：核查 C11 atomics、发布/获取和弱内存；
- **TLA+ / TLAPS（如可用）** 或人工 refinement mapping：证明 C 动作到 TLA+ action
  的对应；
- **端口/汇编**：先建立最小合同和测试，再考虑形式化；完整二进制 refinement 仍是
  长期工作。

## 5. 下一步优先级

1. 增加 idle、完整 scheduler combined 策略/扫描和真实 class/context-switch 语义；
2. 在锁栈选择一个最小模块做 Frama-C/ACSL 或人工 simulation proof 试点；
3. 在 CBMC 中建立可观测的抽象状态断言，逐步接近 refinement obligation；
4. 把 C11 atomics 和端口/汇编合同单列出来；
5. 再评估是否值得对部分模块做 Frama-C 证明和完整 refinement。
