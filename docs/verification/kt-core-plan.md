# kt core 形式化验证计划

状态：进行中。semaphore、completion、rwlock、scheduler/IRQ、scheduler locks、scheduler combined、task lifecycle、scheduler classes、load balance、spinlock、waitqueue、mutex、rt_mutex、timers 和 timer migration 的 TLA+ 模型已完成并通过 TLC；十五个 CBMC harness 已完成并通过。idle、完整调度器策略/扫描、timeout/PI 的完整 boundary、弱内存和最终 C/asm refinement 尚未完成。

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

完整的 C/asm refinement 仍是后续目标；当前已建立 TLA+/C 映射和 bounded C harness（见 `lock-c-refinement.md`）。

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

### WP1c：锁栈与 C refinement 起点

新增四个 TLA+ 模型：

- `Spinlock.tla`：锁 word owner、spin/holding、plain/irq 获取、preempt/IRQ save-restore；
  TLC：37 states generated，17 distinct，无错误。
- `WaitQueue.tla`：条件重查、signal-one/all、timeout stale node、queue/state 不变量；
  TLC：344 states generated，55 distinct，无错误。
- `Mutex.tla`：owner、FIFO waiters、block/unlock/wake、非递归约束；
  TLC：37 states generated，19 distinct，无错误。
- `RTMutex.tla`：owner/waiter/blocked_on、优先级继承、最高优先级直接交接、无等待环假设；
  TLC：373 states generated，106 distinct，无错误。

C 级新增四个 harness，直接编译 `spinlock.c`、`waitqueue.c`、`mutex.c`、`mutex_rt.c`，
详见 `verification/cbmc/README.md`。`lock-c-refinement.md` 给出了状态映射、动作对应、
TCB/假设和仍然缺少的 simulation/refinement obligations。

### WP1b：task 完整生命周期

`verification/tla/TaskLifecycle.tla` 建模 slot 生命周期：

- NEW → READY → RUNNING → BLOCKED/DEAD；
- create 增加 generation，enqueue/dispatch/yield/block/wake；
- exit 发布 DEAD，但 `exit.done` 只能在下一个任务签收切换后发布；
- join claim 与 release：只有 DEAD 且 `exit.done` 才能释放 slot；重复 join 被拒绝；
- slot 归属与状态不变量；
- TLC：3701 states generated，1221 distinct states，无错误。

CBMC 侧的 task_harness、task_create、task_join、task_block、task_exit 对应验证这些
路径的局部 C 代码，但 waitqueue 与真实调度切换仍有 stub 边界。

### WP2：调度器 TLA+

当前 `verification/tla/SchedulerIRQ.tla` 已加入 `rq_lock` 和本地 IRQ 状态：

- 2 CPU、3 任务、固定亲和性；
- 每 CPU 的 current、runqueue、need_resched、`rq_lock`、本地 `irq_disabled`；
- 锁获取/释放保存并恢复本地 IRQ 状态；
- 调度器状态动作要求持有对应 `rq_lock` 且本地中断关闭；
- `TimerIRQ`/`ReschedIPI` 只在本 CPU 中断使能时允许设置 `need_resched`；
- 验证 `rq_lock` 持有 implies 本地 IRQ 关闭，以及 current/runqueue/亲和性不变量；
- TLC：11169 states generated，1920 distinct states，无错误。

`verification/tla/SchedulerLocks.tla` 是独立的远端锁/IRQ 竞争模型：

- per-CPU `rq_lock` owner、held/request/waiting 状态；
- 请求一个/两个 CPU 锁，按最小编号先获取；
- 远端 CPU 持有本地锁时，IRQ handler 进入 waiting，锁释放后才能 acquire；
- 验证 owner/held 一致、held/request 不重叠、等待目标在请求集合中、
  持有锁低于等待目标、无自等待、无两 CPU 等待环、IRQ waiting 不持锁；
- TLC：373 states generated，160 distinct states，无错误。

SchedulerIRQ 本身仍未覆盖迁移、idle、RT/fair、`preempt_count` 和 liveness；
`verification/tla/SchedulerCombined.tla` 把 SchedulerLocks 的锁/IRQ handler 状态与
SchedulerIRQ 的任务 current/runqueue/state 结合：

- 2 CPU、2 任务、固定亲和性；
- 本地/远端 CreateBy/WakeBy 要求持有目标 CPU 的 `rq_lock`；
- 本地 Dispatch/Preempt/Yield/Block/Exit 要求持有本地 `rq_lock`、无 pending request；
- Timer IRQ 在本地无锁操作时触发；handler 等待本地 rq_lock/owner，获取后设置
  `need_resched`；
- 验证锁 owner/held/wait 不变量、任务 current/runqueue 不变量和 IRQ handler 的锁关系；
- TLC：45781 states generated，16000 distinct states，无错误。

SchedulerLocks、SchedulerIRQ 和 SchedulerCombined 仍是 2 CPU 抽象，不含迁移、idle、
RT/fair、`preempt_count` 和 liveness。

`verification/tla/SchedulerClasses.tla` 建模单 CPU 的 RT/fair/idle 选择与队列规则：

- RT 优先于 fair/idle，RT 按优先级选择，fair 按最小 vruntime 选择；
- RR slice 消耗与重新入队；
- fair tick 按权重推进 vruntime；
- 验证 current 类优先级、RT 最高优先级、fair 最小 vruntime、ready/blocked 不重叠等；
- TLC：5633 states generated，2024 distinct states，无错误。

`verification/tla/LoadBalance.tla` 建模负载均衡/迁移约束：

- 未 pinned fair 任务可迁移，RT/pinned/hrtimer 任务不迁移；
- 未 pinned fair READY 任务按最低负载和较小 CPU 编号选择；
- idle CPU 从至少有两个 fair-ready 任务的源 CPU 拉取一个未 pinned 任务；
- 验证 pinned、RT、hrtimer 的 affinity 不变量；
- TLC：23137 states generated，2304 distinct states，无错误。

### WP3：C 级有界模型检查

为 `kernel/locking/*.c`、`kernel/task.c` 和调度器关键路径建立 CBMC harness：

- stub 端口/宿主函数；
- 小任务池、小 SMP、小 tick；
- 断言状态不变量和内存安全；
- 对自定义上下文切换和任意 IRQ 交错使用 TLA+ 抽象，不能指望 CBMC 完整模拟。

当前已完成十五个 bounded harness：

- `verification/cbmc/sem_harness.c`
- `verification/cbmc/completion_harness.c`
- `verification/cbmc/rwlock_harness.c`
- `verification/cbmc/task_harness.c`
- `verification/cbmc/task_create_harness.c`
- `verification/cbmc/task_join_harness.c`
- `verification/cbmc/task_block_harness.c`
- `verification/cbmc/task_exit_harness.c`
- `verification/cbmc/scheduler_harness.c`
- `verification/cbmc/sched_class_harness.c`
- `verification/cbmc/sched_balance_harness.c`
- `verification/cbmc/spinlock_harness.c`
- `verification/cbmc/waitqueue_harness.c`
- `verification/cbmc/mutex_harness.c`
- `verification/cbmc/rt_mutex_harness.c`
- stubs 与 hooks 位于 `verification/cbmc/`
- 运行：`make verify-cbmc`，CBMC 5.95.1；
- 十五个 harness 均 `VERIFICATION SUCCESSFUL`；
- 所有 harness 启用 unwinding assertions；scheduler harness 使用 `--unwind 128`
  覆盖 `kt_sched_init()` 的 100 个 RT 优先级循环；
- semaphore/completion 只验证无 waiter 的非阻塞路径；rwlock 增加 waiter 唤醒、
  writer 优先/直接交接和阻塞获取循环（用 harness hook 模拟 peer wakeup）；
- task harness 验证 storage/句柄/canary；task_create 使用默认 1 槽任务池验证创建
  状态/身份/canary 和满池拒绝；task_join 验证 join 回收、扩展 release、generation
  保留和重复 join 拒绝；task_block 验证 `kt_task_prepare_block()` 的 wait queue/sleepq；
  task_exit 验证 DEAD/status 发布、ext detach 和调度点；
- scheduler harness 验证 init/current/resched/tick/kick、CPU-pair 锁序、enqueue、
  unblock 和 idle→ready 的 `kt_sched_schedule()` 状态转换；pick_next 使用 harness
  的 fair class stub，不验证 RT/fair class 内部逻辑和 context switch；
- sched_class harness 编译真实 fair/RT/idle class，验证 fair 排序/权重 tick、RT
  优先级选择/RR slice 和 idle 兜底；
- sched_balance harness 编译真实 sched_balance/fair/idle class，验证 unpinned
  placement、idle pull、READY 迁移和 BLOCKED tick deadline 重基；该 harness 关闭
  `--conversion-check`，因为 `kt_timer_tick_reached()` 的 `(int32_t)(now - deadline)`
  是项目已有的有符号回绕惯用法，仍需单独做可移植性审查；
- 锁 harness 直接编译真实 spinlock/waitqueue/mutex/rt_mutex 实现，验证锁字、preempt/IRQ
  flags、waiter 链表、阻塞/唤醒、FIFO mutex 和两级 PI 继承；调度器/任务上下文仍由
  stub/hook 提供；
- timeout/PI、rt_mutex、完整调度器的 block/wake 语义和弱内存仍由 TLA+ 或后续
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

`verification/tla/TimerMigration.tla` 是独立的多 CPU tick deadline 重基模型：

- 2 CPU、2 任务，每 CPU 的 tick 域使用不同偏移；
- `SetTimer`/`SetHrtimer`/`Advance`/`Expire`/`Cancel`/`Migrate`；
- 验证 waiting 任务的 local deadline 始终等于 absolute deadline + CPU offset；
- 验证非 waiting 任务不会早于 absolute deadline 被标记完成；
- 验证 hrtimer 任务等待期间不迁移；
- TLC：250573 states generated，24556 distinct states，无错误。

仍未覆盖 hrtimer 队列链表、精确 tick/hrtimer 周期硬件行为、多 CPU timer 与调度器
锁的联合模型、迁移触发路径和 liveness。

### WP6：TLA+ → C → 汇编/端口 refinement

锁栈已经完成两个候选模块的人工 simulation proof 试点：

- `mutex-simulation-proof.md`：`Mutex.tla` → `mutex.c`；
- `spinlock-simulation-proof.md`：`Spinlock.tla` → `spinlock.c`，作为 mutex 内部锁 lemma。

它们给出状态映射、动作对应、simulation relation、TCB、各 case 证明义务和未完成项。
结论是“映射和证明义务已写清”，不是机器检查的完整 refinement。

当前只有计划和边界，未完成机械化的 refinement 证明。详见
`docs/verification/refinement-plan.md`：

- 定义状态抽象映射和动作细化 obligation；
- 明确 `rq_lock`、本地关中断、锁序、原子发布和端口/汇编 TCB；
- CBMC harness 目前只提供 bounded C 级支持，不能替代 refinement；
- 完整 C/asm refinement 仍需 Frama-C/ACSL、CBMC、GenMC/herd7 或 TLAPS 等工具
  以及端口合同。

## 5. 当前结论

semaphore/completion/rwlock/scheduler-IRQ/scheduler-locks/scheduler-combined/
task-lifecycle/scheduler-classes/load-balance/spinlock/waitqueue/mutex/rt_mutex/timers/
timer-migration 的协议模型都已通过 TLC；十五个 CBMC harness 也通过。验证仍停留在
协议层和小范围 C 状态逻辑，没有 idle、完整任务/调度器阻塞语义、timeout/PI 的完整
边界、弱内存或 C/asm refinement。TLC 首次运行发现并纠正了 semaphore 的错误安全性质
假设（`MaxCount` 不限制并发 permit holder 数）。下一步应补 idle/完整调度器语义和
timeout/PI 等 C 路径，并在锁栈试点 simulation/refinement proof。
