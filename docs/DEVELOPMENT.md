# task-lab 开发记录

> 这是 task-lab 发展过程的记录和学习日志，保留阶段实现细节和历史路径。
> 当前 `kt` 库的入口、发布边界和宿主接入方式见 [README.md](../README.md)、
> [docs/porting.md](porting.md) 和 [docs/extensions.md](extensions.md)。
> 下文出现的“当前状态/当前约定”是各阶段完成时的快照，不代表最新接口。

Avatar OS task 专项学习项目：用 **x86_64 + QEMU/KVM** 做一个 kernel-only（只有内核线程）的小内核，逐阶段学习任务切换、调度、中断、锁与 RT。

学习计划主入口：[TASK_LEARNING_PLAN.md](TASK_LEARNING_PLAN.md)（从 Avatar 仓库复制的一份工作副本）。
概念与 Avatar 实现参考：`/home/ajax/Desktop/Project/Kernel/avatar-next/docs/EXECUTION_MODEL.md`。

## 当前状态

**阶段 1a–7 已完成；阶段 8a（RT 前置：高精度时间基准、hrtimer 与观测路径）与
阶段 8（RT 调度类、唤醒抢占与 `rt_mutex` 优先级继承）均已完成。阶段 8 后补充了
任务生命周期：`KT_TASK_STATE_DEAD`、任务入口返回、`kt_task_exit()`、`kt_task_join()` 与
静态槽回收（ADR 0015）。任务执行域扩展（kt_task_ext）第一阶段骨架也已加入：
kernel-thread 任务挂显式执行域扩展，调度属性通过 `struct kt_task_attr` 与执行域创建
分离；user thread/vCPU 域仅保留结构占位。架构无关运行时也已落地：
任务/调度/锁核心通过 `include/kt/kernel_cpu.h` 和 `include/kt/kernel_port.h` 访问宿主，
不再包含 x86_64、trap 或 LAPIC 头；参考 port 位于 port/x86_64/。宿主 APIC、trap/IRQ
统计、诊断和 latency 状态在 task-lab 的 `struct host_cpu` 中；高精度时钟、tick/hrtimer
逻辑由独立 kernel/time/ 模块拥有，硬件时钟读取、one-shot 定时器编程和定时器中断入口在
port/x86_64/time_port.c。模块公共 API 已统一到 `include/kt/`、`kt_` 函数/类型前缀和
`KT_` 常量前缀。**
里程碑 tag：

- `phase1a-1-boot-serial`：BSP 到 C、串口、测试基线；
- `phase1a-2-idt`：IDT、trap frame、基本异常；
- `phase1a-3-lapic`：per-CPU GS、LAPIC、自 IPI、idle 原语；
- `phase1a-complete`：AP 启动、每核栈、等待上线、跨核 IPI 与 idle 验收；
- `phase2-complete`：task 抽象、静态任务栈、手工上下文切换与 canary/callee-saved 验收；
- `phase3-complete`：per-CPU current/runqueue/idle、FIFO 协作式调度与 4 任务轮转验收；
- `list-port`：移植 Avatar 双向链表 `kt_list_t/kt_list_node_t`，run queue 改用链表节点，
  增加 `TEST PASS: list` 覆盖率检查；
- `phase4-complete`：LAPIC timer、trap 返回抢占、need_resched/irq_depth 与 console 锁；
- `phase5-complete`：per-task `preempt_count`、`kt_spin_lock`/`kt_spin_lock_irqsave`、
  `kt_preempt_enable` 消费 `need_resched`，console 锁迁移到正式 irqsave spinlock；
- `phase6-complete`：BLOCKED 状态、等待队列与 tick 超时、`kt_task_block`/
  `kt_task_unblock`、`on_cpu`/`wake_pending`，以及非递归睡眠 mutex；
- `smp-bridge`：per-CPU `rq_lock`/sleepq、AP scheduler/idle/timer、任务亲和性、
  跨核唤醒与 reschedule IPI，SMP=2/4/8 的 affinity/spinlock/mutex 验收；
- `phase7a-complete`：`kt_sched_class` fair/idle、权重与 vruntime、固定 tick 公平
  调度验收，以及 READY/BLOCKED 的 `kt_task_set_affinity` 基础；
- `phase7c-complete`：pinned/unpinned fair 任务、创建/唤醒放置、idle pull、
  switch-out 签收和 balance/stress 验收；
- `phase7-complete`：阶段 7 总计验收（公平调度、SMP、跨核唤醒、迁移与 idle pull）；
- `phase8a-complete`：RT 前置的 TSC 时间基准、LAPIC TSC-deadline one-shot、
  hrtimer 高精度睡眠、常开延迟观测和 fair 性能基线；
- `phase8-complete`：RT 调度类（优先级 1..99、FIFO/RR）、RT 唤醒抢占、
  `rt_mutex` 优先级继承/PI 链、RT 功能与性能验收。

### Commit 审查与双倍测试

`420b141..ad05b0b` 的 19 个提交已完成逐批审查并补充 `tests/review_*`
对抗测试：静态 `TEST PASS` 标记从 74 增至 148（2 倍），完整 clean 回归为
42/42 次 QEMU 启动通过。审查确认并修复了 F1–F8 八项调度/同步缺陷；F7 的
丢唤醒已在 SMP=8 下用最终 race 测试对旧调度器复现。逐条证据、修复和验证
见 [`docs/review/commit-audit.md`](docs/review/commit-audit.md)。

### 阶段 1a 已实现

- Multiboot1 32 位保护模式 → 64 位长模式；
- 恒等映射：0..1 GiB 用 2 MiB 页；IOAPIC/LAPIC 的 2 MiB 窗口映射为 uncached；
- GDT、BSS 清零、静态启动栈、COM1 串口、`console_printf`、`panic`；
- 256 项 IDT、统一 trap frame、`#BP` 返回路径、致命异常现场打印；
- per-CPU 控制块、`IA32_GS_BASE` 指向本核 `struct kt_cpu`、每核计数器与栈；
- xAPIC 初始化、固定 IPI、INIT/SIPI、EOI；
- AP 低地址 trampoline（实模式 → 32 位 → 长模式）、每核栈、AP C 入口、
  顺序 INIT-SIPI、等待 online、BSP→AP IPI 计数验证、每核 idle；
- QEMU/KVM 测试脚本：串口协议、超时、PASS/FAIL、`SMP=1/2/4` matrix、
  per-CPU online 行与唯一 APIC ID 检查。

### 阶段 2 已实现

- `struct kt_task`：`sp`、内核栈边界、状态、入口、参数、id、name；
- 静态 task 池与每任务 16 KiB 内核栈；BSP 的 boot stack 作为 boot task 的栈；
- `arch_context_switch`：保存/恢复 callee-saved GPR（rbx、rbp、r12-r15）和 RSP；
- 新任务初始栈帧 + trampoline（r12 传 task 指针，先检查 16 字节栈对齐）；
- 任务状态机 `NEW → READY → RUNNING` 的基本检查，切换前要求 IF=0；
- 每任务栈底 64-bit canary、任务不能返回的 `kt_task_bootstrap` 检查；
- 两个任务 A/B 手工切换 20 轮；callee-saved 专用寄存器压力测试；
- `make test-phase2` 自动验收；`make test-matrix` 仍用于阶段 1a 回归。

### 阶段 3 已实现

- `struct kt_cpu` 增加 per-CPU 的 `current`、`idle_task`、FIFO run queue (`kt_list_t`)；
- `struct kt_task` 用 `kt_list_node_t run_node` 链接 run queue；READY 非 idle 任务
  在队列上，RUNNING 任务不在队列上，idle 任务永不入队；
- `include/kt/list.h` 移植自 Avatar 的双向链表；阶段 3 的 run queue 已使用它，
  `selftest` 额外做了一遍 list 构造/插入/删除/遍历/`kt_list_node_parent` 检查；
- CPU0 的 boot task 在 `kt_sched_init()` 中同时成为 `current` 和 `idle_task`；
  AP 仍走阶段 1a 的 idle 循环（阶段 3 只验证 SMP=1）；
- `kt_sched_enqueue()` 入队、`kt_sched_yield()` 主动让出、`kt_sched_schedule()`
  核心调度；当前任务非 idle 时先 READY 入队尾，再按 FIFO 取下一个；
- 队列空时回退 idle；`next == prev` 时不切换（单任务 yield 不产生切换）；
- 阶段 3 测试路径保持 IF=0、timer masked，没有抢占、没有 block/exit/wait queue；
  阶段 4 的 timer/抢占通过单独的 selftest 与正常路径启用；
- 新增 `kt_task_switch_raw()` 给调度器使用；阶段 2 的 `kt_task_switch()` 仍保留为
  手动状态检查版本；
- 正常 BSP idle 路径先 `kt_task_init_boot()` + `kt_sched_init(&kt_task_boot)`（阶段 4
  再加入 `kt_timer_start()`），再进入 boot/idle 任务的 `cpu_idle_loop()`；
- `make test-phase3` 验收：4 个 worker 各轮转 5 次、空队列保持 idle、
  LAPIC timer 仍 masked、IF=0、任务只通过 `kt_sched_yield()` 让出。
- 注：阶段 7a 已将 run queue 升级为 fair 类按 vruntime 排序；阶段 3 无 timer，
  所有 fair 任务 vruntime 相同，因此该测试仍按等权 round-robin 顺序通过。

### 阶段 4 已实现

- LAPIC timer：用 PIT 标定 10 ms，周期模式 1 kHz，向量 `0x20`；
- timer IRQ 只做三件事：`timer_ticks++`、置本 CPU `need_resched`、EOI；
  ISR 不调用 `kt_sched_schedule()`（阶段 6 在 tick 上追加 sleep-timeout 扫描，
  仍不调度）；
- trap 入口/出口：`trap_dispatch()` 用 per-CPU `irq_depth` 包住 handler；
  assembly 在 `trap_dispatch()` 返回后、恢复 GPR/IRETQ 前调用
  `trap_return_check()`，由它消费 `need_resched` 并进入调度；
- `kt_sched_schedule()` 保存/恢复中断标志、拒绝 IRQ context 调用、清
  `need_resched`；任务在 trap 返回路径被切换，trap frame 留在该任务栈上；
- 新任务经 `kt_task_bootstrap()` 以 IF=1 进入；阶段 2/3 的 selftest 任务在入口
  显式关中断，保持各自阶段的 IF=0 契约；
- console 串行化：公共输出函数用“本地关中断 + 全局原子 spinlock”包住一次
  完整输出，内部使用 raw 输出函数避免递归；timer/IPI ISR 不打印
  （阶段 5 已迁移到正式 irqsave `kt_spinlock_t`）；
- 正常 BSP 路径在 `kt_sched_init()` 后调用 `kt_timer_start()`；阶段 1a/2/3 的
  selftest 路径不启动 timer；
- `make test-phase4` 验收：两个从不 yield 的 worker 被 1 kHz timer 抢占，
  校验 timer tick、trap 返回调度计数、运行队列/idle 状态和 canary；
  两个 worker 各输出一条 2048 位数字的 `CONSOLE-A/B` 长行，harness 用
  regex 校验整行在串口日志中连续出现，验证 console 锁在 timer 抢占下
  不被中断。

### 阶段 5 已实现

- `struct kt_task` 增加 per-task `preempt_count`；`kt_preempt_disable()` /
  `kt_preempt_enable()` / `kt_preemptible()` 基于它工作，任务切换后计数跟随任务。
  为避免 IF=1 的普通 spinlock 在读写 per-CPU current/need_resched 时被抢占并
  迁移，这三个函数都在短暂关中断下读取或更新任务计数；`kt_preempt_enable()` 在
  计数归零且调用方 IF 开启时，保持关中断消费 `need_resched` 并调度，再恢复
  调用方 IF；
- `include/kt/spinlock.h` 引入 `kt_spinlock_t`（实现位于 `kernel/locking/spinlock.c`），锁对象只有 lock word：
  - `kt_spin_lock()`：`kt_preempt_disable()` + 原子获取，不关中断；
  - `kt_spin_unlock()`：释放 + `kt_preempt_enable()`；
  - `kt_spin_lock_irqsave()`：保存 flags 到调用点局部变量、关本地 IF、获取锁；
  - `kt_spin_unlock_irqrestore()`：先释放锁（`kt_preempt_enable()` 此时仍 IF=0），
    再恢复调用点 flags，pending timer IRQ 由 trap 返回路径处理；
- timer ISR 仍然只 tick/EOI，并按当前类 `kt_sched_class.tick()` 的结果决定是否
  置 `need_resched`（阶段 8 起 fair/idle 返回 true，RT FIFO 返回 false，RR 仅在
  时间片耗尽时返回 true）；`trap_return_check()` 只在 `kt_preemptible()` 时消费
  `need_resched`。持普通 spinlock 时 timer IRQ 仍发生，但不会切走持锁任务；
- `kt_sched_schedule()` 拒绝 IRQ context 和 `preempt_count != 0` 的调用；
  `kt_preempt_enable()` 在计数归零且调用方 IF 已开、存在 pending `need_resched`
  时，在仍关中断的状态下直接调度，然后恢复调用方 IF，避免检查/切换之间被
  抢占或迁移；
- console 锁迁移为正式的全局 irqsave spinlock；公共输出仍包住完整一次调用，
  raw 输出函数避免递归，ISR 不打印；
- 首次 console 输出前必须先初始化 per-CPU GS（`cpu_init_local(0)`）；
  console 锁的抢占计数会通过 `this_cpu()` 读取当前任务；
- `make test-phase5` 验收：A 持普通 spinlock 跨 5 个 timer tick，期间 timer
  IRQ 发生但 B 不被调度；A 解锁后 `kt_preempt_enable()` 让 B 运行。B 持 irqsave
  spinlock 忙等 10 ms，期间 `timer_ticks` 不前进；解锁恢复 flags 后 pending
  timer tick 触发 trap 返回并切回 A。验收校验锁对象解锁、preempt_count 泄漏、
  run queue/idle 状态与 canary。

### 阶段 6 已实现

- 任务状态增加 `KT_TASK_STATE_BLOCKED`；`struct kt_task` 增加 `wait_node`、
  `wait_queue`、`wait_timed`/`wait_deadline`、`on_cpu`、`wake_pending`；
- 调度器识别 BLOCKED current 任务，并处理“任务仍在 CPU 上就被唤醒”的窗口：
  唤醒先记为 `wake_pending`，由 `kt_task_block()` 的取消路径或 trap 返回调度器
  重新入队，避免丢失唤醒或同一任务同时在队列/CPU；
- `kt_task_block()` / `kt_task_unblock()`：
  - 上层阻塞原语在各自内部锁下完成“检查条件 + 插 wait_node + 置 BLOCKED”，
    释放锁后才调用 `kt_task_block()`；
  - `kt_task_unblock()` 可在任务/IRQ 上下文调用，只做唤醒/入队，不调度；返回
    true 表示本次调用新增了一次唤醒，目标已经 READY/RUNNING 或已有
    wake_pending 时返回 false；
- `include/kt/waitqueue.h` / `kernel/locking/waitqueue.c`：
  - `kt_wait_queue_t` 自带 spinlock 和 waiter 链表；
  - `kt_wait_queue_wait(wq, cond, arg, timeout_ticks)` 在同一把队列锁下检查条件、
    入队并置 BLOCKED，返回条件成立或超时；
  - 条件/更新回调在队列锁内执行，禁止睡眠/阻塞/再取锁；
  - `kt_wait_queue_signal_one/all()` 在同一锁域内更新条件并唤醒；
  - 超时唤醒不获取 waitqueue 锁，因此已超时但尚未运行的等待者可能残留
    `wait_node`。`kt_wait_queue_wake_one()` 会移除并跳过这些 stale 节点，直到
    真正唤醒一个 BLOCKED 等待者，避免一次 `signal_one` 被空等待者吞掉；
  - `kt_wait_queue_update()` / `kt_wait_queue_wake_one/all()` 保留给显式拆步场景；
- 基于 tick 的超时：
  - 定时器 tick 在 `timer_ticks++` 后调用 `kt_task_sleep_tick()`；阶段 6 最初扫描
    静态任务池中到期的 `wait_timed` 任务；SMP 基础已改为每 CPU 的 sleepq
    （见 ADR 0009），timer ISR 仍绝不调用 `kt_sched_schedule()`；
  - `kt_task_sleep_ticks(ticks)` 提供无等待队列的纯 tick 睡眠；
  - 使用显式 `wait_timed` 标志和 wrap-safe 的 `kt_timer_tick_reached()`，避免把
    deadline=0 误当作“无超时”；
- 阻塞断言：`kt_task_assert_can_block()` 拒绝 IRQ context、持锁
  (`preempt_count != 0`)、idle task、非 RUNNING 状态和 IF=0：所有阻塞原语在
  入口调用它；
- `include/kt/mutex.h` / `kernel/locking/mutex.c`：
  - 非递归、非 PI 的睡眠 mutex，内部 spinlock 保护 owner + FIFO waiter 链表；
  - owner 检查、入队、置 BLOCKED 在同一锁下；解锁清 owner 并唤醒一个 waiter；
  - 同一任务递归加锁、非 owner 解锁显式 panic；
- `make test-phase6` 验收：
  - `kt_wait_queue_wait` 的 tick 超时和 `kt_task_sleep_ticks` 的纯睡眠超时；
  - 确定性的“wake before block”测试（分别经过 `kt_task_block()` 入口和直接进入
    调度器）；
  - 128 轮交替生产/消费，验证等待/唤醒不丢事件；
  - 两个 worker 在 mutex 内做 read-yield-write 计数，验证互斥与阻塞；
  - 检查 wait queue、mutex 所有者、超时状态、canary 和完成条件。

### SMP 基础（7b 前置）已实现

- 每个 CPU 的调度状态增加 `rq_lock` 与本地 `sleepq`；AP 在 C 入口创建静态
  `ap-idle` 任务（使用 AP 栈），完成 `kt_sched_init()`/`kt_timer_start()` 后才置
  online；CPU0 仍使用 boot task 作为 idle task。
- `struct kt_task` 增加 `cpu_affinity`；`kt_task_create_on(cpu, ...)` 创建钉在
  指定 CPU 的任务，`kt_task_create()` 默认钉在当前 CPU；SMP bridge 阶段不做
  迁移/负载均衡（7a 加入 READY/BLOCKED 的显式 `kt_task_set_affinity` 基础，7c
  加入自动迁移/负载均衡）。
- `kt_sched_enqueue()`/`kt_task_unblock()` 在目标 CPU 的 `rq_lock` 下入队或置
  `wake_pending`，设置目标 `need_resched`，必要时向目标 CPU 发送向量 `0xF1`
  的 reschedule IPI；timer/IPI ISR 只负责计数、EOI，并按当前 `kt_sched_class.tick()`
  的结果或事件决定是否置 `need_resched`，仍不调度。
- `kt_sched_schedule()` 只在决定阶段持有本 CPU `rq_lock`，释放后才调用
  `kt_task_switch_raw()`；`on_cpu`/`wake_pending` 状态机保证同一任务不会同时在
  CPU 上和 runqueue 中。
- 等待队列/mutex 到 `rq_lock` 的锁顺序固定为 condition lock -> target
  `rq_lock`；阶段 8 的 `rt_mutex` 锁顺序为全局 `rt_mutex_pi_lock -> rq_lock`。
  timer tick 只扫描本 CPU sleepq，不获取 wait queue/mutex 锁；超时后由等待者
  醒来时自己摘除可能残留的 `wait_node`。
- BSP 在启动 AP 前用 PIT 标定 LAPIC timer 一次，AP 复用标定值（避免多个 CPU
  并发使用 PIT）；阶段 1a/2–6 的单核 selftest 仍让 AP 走阶段 1a direct idle，
  normal 启动和 `selftest=smp` 才在 AP 上启动 scheduler/timer。
- `make test-smp`/`test-smp-matrix` 验收 SMP=2/4（另手工跑了 SMP=8）：每 CPU
  pinned worker、跨 CPU spinlock 计数、真实阻塞后的跨核 wait 唤醒与 IPI 计数、
  双 CPU mutex read-yield-write，以及每 CPU timer tick 检查。

### 阶段 7a 已实现

- 新增 `include/kt/sched_class.h`；`struct kt_task` 增加 `sched_class`、`on_rq`、
  `weight`、`vruntime`、`runtime_ticks`。每 CPU 的 scheduler 按静态优先级表
  `fair -> idle` 选类（阶段 8 已在 fair 前加入 RT，当前为
  `RT > fair > idle`）；`kt_sched_schedule()` 不再写死 fair 策略；idle 类返回本 CPU
  的 idle task 且永不入队。
- fair 类以 per-CPU `runq` 保存 READY fair 任务，按 vruntime 升序排列并选择
  最小值；相同 vruntime 保持稳定顺序。默认权重 1024，范围
  `1..1048576`；每个 tick 的 vruntime 增量为
  `1024 * 1024 / weight`（1024:2048 对应 1:2 份额）。
- 新增 `kt_sched_tick()`：timer ISR 在 `kt_task_sleep_tick()` 后调用它，在本地
  `rq_lock` 下调用当前任务的 `kt_sched_class->tick()`；阶段 7a 的 fair 类推进
  `vruntime`/`runtime_ticks`。阶段 8 起 `tick()` 返回是否需要重新调度的 bool，
  fair/idle 返回 true、RT FIFO 返回 false、RR 仅时间片耗尽返回 true。ISR 仍不
  调度。
- 唤醒/新建任务的 vruntime 规则：入队时把 vruntime 至少抬到本 CPU 当前最小
  可运行 fair vruntime（runq 队首 + 当前 fair 任务）；已有更高 vruntime 的保留，
  不做无界睡眠补偿；相同 vruntime 按到达顺序排队。
- 显式 `kt_sched_yield()` 的 fair 任务重新入队时，会把 vruntime 抬到当前 runq
  末尾任务的 vruntime 再按稳定顺序插入，因此总会排到同 CPU 所有现有可运行
  fair 任务之后；只有一个可运行任务时仍会立即选回自己。RT 的队首/队尾规则
  保持不变。
- `kt_task_set_weight(task, weight)` 只作用于 fair 任务，不重排队列；只影响后续
  tick 记账。参数/目标 CPU 的前置条件和返回 false 的情形见 `kt/task.h`。
- `kt_task_set_affinity(task, cpu)` 支持 READY（已入队/未入队）和 BLOCKED
  off-CPU 任务：READY 已入队时按源/目标 CPU 升序取两把 `rq_lock`，dequeue ->
  改 affinity -> enqueue，设置目标 need_resched，必要时发 reschedule IPI；
  READY 未入队只更新 affinity；BLOCKED 时移动 sleepq，并把绝对 timeout
  deadline 从源 CPU tick 域重基到目标 CPU tick 域。RUNNING/on_cpu、idle 任务、
  无效/离线的 CPU 返回 false；不做正在运行任务迁移或负载均衡。
- `make test-fair` 验收 fair 权重：3 个 fair worker 权重 1:2:1，controller
  睡 200 tick 后读 `runtime_ticks`；并验证无 fair 任务时 idle 回落、类指针和
  真实执行计数。
- `make test-affinity` 验收 affinity：SMP=2/4/8 上 RUNNING 迁移被拒绝、READY
  迁移发 IPI 并在目标 CPU 运行、BLOCKED（带 tick 超时）迁移后在新 CPU 超时
  醒来；测试刻意让 AP timer 比 BSP 早 100 ms 启动以验证 deadline 重基。
- `make test-phase7a` 依次跑 `test-fair` 与 `test-affinity`。阶段 1a/2–6 的
  单核 selftest 仍保持 AP direct idle（阶段 2–6 固定 SMP=1）；normal 与
  SMP bridge 模式下每个 CPU 仍有 scheduler/idle/timer；SMP bridge 回归
  SMP=2/4/8 通过。

### 阶段 7c 已实现

- `struct kt_task` 增加 `pinned` 与 `switching_out`；`cpu_affinity` 仍是当前具体的
  CPU 编号。`kt_task_create()`/`kt_task_create_on()` 默认 pinned；
  `kt_task_create_unpinned()` 创建可由调度器自动迁移的 fair 任务；
  `kt_task_set_affinity(task, KT_CPU_AFFINITY_ANY)` 解除绑定。
- 负载指标先采用 (fair weight sum, nr_running)：统计每颗 CPU 上运行中或已重新
  入队的 fair current、调度器已选出但尚未发布为 current 的 `cpu->next_task`，
  以及 fair runq；扫描时按指针去重。最轻 CPU 按 weight sum、再按 nr 选择，平手
  保留较小 CPU 编号。`kt_sched_enqueue()` 为新 unpinned 任务选最轻 CPU；
  `kt_sched_unblock()` 对 off-CPU 的 unpinned 任务做唤醒放置。pinned、仍在 on_cpu
  或正在切换中的任务不会被唤醒迁移。
- idle pull：`cpu_idle_loop()` 在 halt 前调用 `kt_sched_balance_idle()`。本地是 idle
  且 rq 为空时，扫描其他在线 CPU 上“有 unpinned READY victim 且至少两个 fair
  runnable 任务”的源 CPU，按最高 weight sum 选择；取 runq 尾部（高 vruntime）
  victim，按源/本地 CPU 升序获取两把 `rq_lock`，dequeue -> 改 affinity -> enqueue，
  置本地 `need_resched`，随后由 idle loop 调度；成功后继续循环而不是 halt，因此
  空闲 CPU 主动拉取，不需要等待下一次 tick。
- 显式 affinity 迁移、创建/唤醒放置、idle pull 的双 CPU 操作都按 CPU 编号升序
  取 `rq_lock`；既有的 wait-queue/mutex condition lock -> target `rq_lock` 的顺序
  不变；timer 仍只取本 CPU `rq_lock`，ISR 不调度。
- switch-out 窗口：调度器在释放 `rq_lock` 前记录
  `prev->switching_out`/`cpu->finish_task`，同时登记被选出但尚未成为 current 的
  `cpu->next_task`；下一个任务在 `kt_task_bootstrap()` 或 `kt_sched_schedule()` 的切换
  后路径调用 `kt_sched_finish_switch()` 签收并清空这两个指针。负载扫描把
  `next_task` 计入并去重，避免切换窗口里整颗 CPU 短暂显示为空载。所有 READY
  迁移路径跳过 `switching_out` 任务，避免其上下文保存尚未完成时被另一颗 CPU
  入队。仍然不支持直接从一颗 CPU 迁移 RUNNING 任务。
- timer 超时唤醒发生在 timer ISR，保留在本地 CPU 入队（不在 ISR 跨 CPU 取锁）；
  如果源 CPU 还有其他可运行 fair 任务，idle pull 可以再迁移。wait queue/mutex 的
  显式信号唤醒走 `kt_sched_unblock()` 的放置路径。
- `kt_task_set_affinity()` 支持 exact CPU 的 READY/BLOCKED 迁移、pin/unpin、在 RUNNING
  任务上仅改 pin 策略（ANY 或当前 CPU）；改绑到其他 CPU 对 RUNNING 仍返回 false。
  BLOCKED 迁移仍搬 sleepq 并按 tick 域重基 timeout。
- 测试：`tests/balance_selftest.c`（SMP=4）用 spawn barrier 验证 unpinned 创建放置、
  pinned hog/guard 不迁移、blocked waiter 从 CPU3 唤醒到 CPU1，以及 CPU1 blocker
  退出后 idle pull；`tests/balance_stress_selftest.c`（SMP=4/8）用 8 个 unpinned
  worker 和 4 个 pinned anchor 做 64 轮“全部阻塞 -> 全部唤醒”迁移压力，每轮要求
  恰好 N 个 done、无重复/丢失、任务按 affinity 运行，并检查 canary 和迁移次数。
- `make test-balance SMP=4`、`make test-balance-stress SMP=4/8`、
  `make test-phase7c`、`make test-phase7`；动态行
  `balance: spread=4 wake_cpu=1 pull_cpu=1` 与
  `balance-stress: kt_cpus=N rounds=64 workers=8 migrations=...`。阶段 7 总计验收的
  公平调度、SMP 调度、跨核唤醒、迁移与空闲拉取、类框架均通过。

### 阶段 8a 已实现（RT 前置）

- **高精度时间基准**：BSP 先用 CPUID.15H/16H 探测 TSC 频率，QEMU 不可得时退回
  PIT channel 2 latch 实测（只用 0x43/0x42，不读 port 0x61）。频率校验区间
  50 MHz..10 GHz；不可信时禁用高精度路径，`kt_time_now_ns()` 退回 CPU0 粗 tick。
  `arch_delay_us/ms` 在时间基准就绪后使用 TSC。
- **LAPIC TSC-deadline one-shot**：TSC 可用且 CPUID.01H:ECX[24] 支持时，
  `kt_timer_start()` 改用 `MSR_IA32_TSC_DEADLINE`，按
  `min(下一个 1 kHz tick, 最早 hrtimer deadline)` 编程；否则退回 PIT 标定的
  周期 1 kHz 模式。只有真实 tick 才增加 `timer_ticks` 和调用 `kt_sched_tick()`；
  hrtimer-only 中断只处理高精度到期和重新编程。长关中断后不补跑 tick，只对齐到
  `now + 1ms`。ISR 仍不调度。
- **hrtimer 高精度睡眠**：per-CPU `hrtimerq` + `kt_task_sleep_until_ns()`，timer
  ISR 在本地 `rq_lock` 下过期 deadline 并唤醒；记录
  deadline→timer ISR 的 `timing.timer_irq_latency_ns`。活跃 hrtimer 任务在 BLOCKED
  期间不迁移；wait queue/mutex 的 timeout 仍按 tick。没有 one-shot 时
  `kt_task_sleep_until_ns()` 向上取整退回 `kt_task_sleep_ticks()`。
- **常开观测路径**：`struct host_cpu.latency` 记录 wake→run、tick_gap、timer IRQ
  延迟和 context switch 次数；`latency_reset_current()` 用于重置测量窗口。
  当前没有 `/proc`/tracefs 入口，通过 `test-perf` 读取打印。
- **性能基线**：`tests/perf_selftest.c`（fair main + fair hog 钉 CPU0，1 ms 绝对
  deadline，100 warmup + 2000 samples）输出总延迟、timer IRQ 延迟、wake→run、
  tick gap 和 switch 计数。阶段 8a clean 回归（SMP=1）为
  `p50=2078 p99=12497 p999=148934 max=152006`（ns），
  `timerirq p99=8256 max=150624`，`wake_avg=1347`，`tick_max=1211830`。
  多次运行的 p50 约 1.9–2.1 µs，p99 约 8–18 µs，p999 约 78–149 µs，尾部受
  QEMU/KVM 宿主调度抖动影响明显；所有测试 `overruns=0 early=0`。
- **尚未加入**：真实 IRQ-off/preempt-off 区间 trace（avatar 的 R0.5 可选层）；
  当前 tick_gap 只是近似，不能当作最大关中断时间的严格上界。

### 阶段 8 已实现（RT 调度类与 `rt_mutex` PI）

- **任务有效 RT 属性**：`sched.policy`（NORMAL/FIFO/RR）、基础
  `sched.rt_priority`（1..99）、临时 `pi.priority`。有效优先级为
  `max(base, pi)`；NORMAL 任务被继承优先级时成为有效 RT FIFO，基础
  policy/priority 不变。基础 RR 任务只有在继承优先级高于自身基础值时按
  FIFO 处理，否则仍为 RR。RT 任务通过 `kt_task_create_rt_on()` 创建并绑定
  指定 CPU；阶段 8 不做 RT 负载均衡，effective-RT 任务及 rt_mutex 等待者
  拒绝 `kt_task_set_affinity()` 迁移。
- **RT 类与队列**：类顺序 `RT > fair > idle`；每 CPU 100 个 per-priority
  FIFO 队列 + 两个 64-bit bitmap。FIFO 与 RR 都支持；RR 时间片 10 tick
  （1 kHz 下 10 ms）。当前 RT 任务被更高 RT 抢占时插回本优先级队首，
  RR 时间片耗尽或显式 yield 时插到队尾；`kt_sched_yield()` 在关中断下设置
  `sched.yield_requested`，避免 FIFO 同优先级任务被无关的 need 轮转。
- **tick 语义**：`kt_sched_class.tick` 改为返回 bool；timer ISR 只在返回 true
  时设置 `need_resched`。fair/idle 仍返回 true；RT FIFO 返回 false；RT RR
  仅时间片耗尽时返回 true，因此 FIFO 不被 tick 抢占。ISR 仍不调用
  `kt_sched_schedule()`，切换仍由 trap 返回/任务上下文调度点完成。
- **RT 唤醒抢占**：本地唤醒/入队/PI 提升后，若 READY 任务是
  effective-RT 且高于当前任务（或当前是 idle），通过 LAPIC self-IPI
  在可抢占点立即触发调度；远端沿用 reschedule IPI。同优先级 RT 不立即
  抢占；IRQ-off、spinlock、preempt_count 边界不被绕过。
- **`rt_mutex` 与 PI**：全局 PI 锁保护 owner/等待者/PI 图；等待者按
  `pi.waiter_prio` 降序排队；阻塞时沿 owner 链传播继承优先级（最多 32 层）；
  unlock 直接转移所有权，pending self-IPI 不会在唤醒前打断 unlock。基础
  policy/priority 不被覆盖。无递归锁、超时、死锁检测或 owner 退出释放；
  普通 `mutex` 仍无 PI。
- **验收**：`make test-rt` 依次跑 `rt-order`（优先级/FIFO/RR）、`rt-wake`
  （同 tick 的 self-IPI 立即唤醒）、`rt-mutex`（普通 mutex 反转对照、
  NORMAL owner 继承、两级 PI 链）、`rt-mutex-smp`（SMP=4 跨核 PI）和
  `rt-perf`（RT FIFO 1 ms deadline 基线）。最终 clean 回归 26/26 次 QEMU
  启动全部 PASS；`rt-order` 的 FIFO `trap_sched_delta=0`、RR 切换
  `rr_elapsed_ticks=10`；`rt-wake` 的 signal/worker tick 相同；PI 测试中
  NORMAL owner 记录 `pi=80` 且 medium 循环数为 0；SMP PI 中 L 在 CPU1
  继承 80 后释放给 CPU2 的 H。
- **性能对照（RT FIFO main + fair hog，1 ms deadline，2000 samples）**：
  最终 26 启动的 clean 回归中，fair 基线为 SMP=1
  `p50=2069 p99=10749 p999=34823 max=36340`、SMP=4
  `p50=2121 p99=9502 p999=75252 max=85780`；RT FIFO 为 SMP=1
  `p50=2327 p99=13918 p999=101048 max=122503`、SMP=4
  `p50=2151 p99=9330 p999=66465 max=127015`。最终回归与额外 3 次运行合计的
  p50/p99/p999 范围（ns）：fair SMP=1
  `1937–2069 / 6002–13383 / 16098–118633`，RT SMP=1
  `1969–2327 / 4507–13918 / 40213–107077`；fair SMP=4
  `1932–2121 / 7870–13670 / 37113–75252`，RT SMP=4
  `2008–2181 / 5678–12009 / 18960–108826`。所有运行 `overruns=0 early=0`。
  在这个“一个 fair hog、main 大部分时间睡眠”的轻载场景中，两者延迟都
  在个位数到一百多 µs，p999/max 主要受 QEMU/KVM 宿主抖动影响，RT 并不
  保证每次都更低；RT 的确定性由优先级/FIFO/RR/PI 功能测试验证。

### 任务生命周期（阶段 8 后）

- **状态与入口**：`KT_TASK_STATE_DEAD` 是退出后的僵尸态。任务入口可以返回，
  等价于 `kt_task_exit(0)`；也可调用 `kt_task_exit(status)` 显式退出。DEAD 任务
  不再进入任何调度队列。
- **回收门槛**：`kt_task_exit()` 只发布 DEAD 并调用调度器，**不在此刻唤醒 joiner**。
  下一个任务在 `kt_sched_finish_switch()` 签收 switch-out 后，才通过
  `kt_task_exit_ready()` 发布 `exit.done`；`kt_task_join()` 等这个事件后才复位槽位。
  因此 DEAD 不等于可以马上复用栈/TCB，SMP 下不会在退出任务仍踩着自己的栈时回收。
- **join 语义**：`kt_task_join(target, &status)` 只能 join 静态任务池中的 live
  （READY/RUNNING/BLOCKED）或 zombie 任务；self、idle、NEW/已回收、已被其他
  joiner claim 的目标返回 false。正常 task context 才能调用，阻塞无超时。
  成功时返回退出码，并把槽位恢复为 `KT_TASK_STATE_NEW`、清空 identity。
- **槽位与生命周期锁**：`task_pool_lock` 串行化槽位分配、joiner claim 和回收；
  验收覆盖 CPU0 controller 创建、CPU1 worker 退出/被 join，以及 SMP=4/8 下
  多 CPU 并发创建/join、两个 joiner 竞争同一 DEAD 目标。未 join 的 DEAD
  任务会一直占着槽位；没有父任务、自动回收或引用计数，join 成功后旧指针失效。
- **退出约束**：`kt_task_exit()` 要求普通 RUNNING 非 idle 上下文、IF=1、
  `preempt_count=0`；持有 `rt_mutex` 会 panic；普通 mutex/wait 对象必须由
  任务退出前自行释放（普通 mutex 持有状态没有集中计数，无法自动检测）。
- **验收**：`make test-task-exit-matrix` 在 SMP=1 和 SMP=4 下跑
  `test-task-exit`；覆盖入口返回/status、blocking join、join 已死亡 zombie、
  超过池容量的 64 轮创建/回收和 self/idle/double join。SMP=4 时 worker 在
  CPU1、controller 在 CPU0，验证跨 CPU 的 switch-out 签收与唤醒。最终 clean
  回归 28/28 次 QEMU 启动全部 PASS（既有 26 次 + lifecycle 2 次）。

任务生命周期已补齐；RT 的多级公平类、EEVDF/nice 完整映射、cgroup、NUMA、
CPU hotplug 和运行中任务迁移等后续内容尚未开始。任务退出/join 为将来 bare VM
的 vCPU/辅助任务生命周期提供基础，但 VM 本身尚未开始。

## 已知限制

- `SMP` 是编译期配置（`KT_MAX_CPUS=8`）；每个 SMP 值使用独立构建目录
  `build/smp<N>/`。
- AP 启动假设 firmware 暴露的 LAPIC ID 为 `0..N-1`，且等于逻辑 CPU 编号。
  没有解析 ACPI MADT/MP table；非默认 QEMU 拓扑或非 0 BSP APIC ID 不保证可用。
- 只有固定向量的 IPI：`0xF0` 普通 IPI 与 `0xF1` reschedule IPI；没有通用
  IPI/vector 分配。LAPIC timer 在阶段 4/5/6、normal 和 SMP bridge 的 BSP 上
  启动，在 normal 和 SMP bridge 的 AP 上也启动；阶段 1a/2/3 selftest 与阶段
  2–6 的 AP 仍保持 timer masked/direct idle。LINT0/LINT1/APIC error 与 legacy
  8259 PIC 仍 masked。PIT 用于 BSP 启动延时、超时轮询和一次性 timer 标定；
  AP 复用 BSP 的 ticks/interrupt，假设各 CPU LAPIC timer 频率相同，不做 per-AP
  标定。
- 正常启动完成后，CPU0 的 boot task 作为 idle task 进入 `cpu_idle_loop()`，
  trap 返回路径在 idle 中消费 `need_resched`；normal/SMP bridge 的每个 AP
  也有自己的 scheduler、静态 idle task 和 timer。阶段 1a selftest 的 idle
  验证仍由 BSP 的一次 `sti; hlt` 唤醒 + AP 的 idle 计数组成。
- 没有 TSS/IST、用户态、每任务地址空间；除 `#BP` 外的异常都按 fatal 处理。
  `kt_task_ext` 目前只有 kernel-thread 域有实际创建和生命周期实现；uthread/vcpu
  扩展只保留类型骨架，trap/VM-exit 钩子、process/VM/vCPU owner 对象及用户态
  返回路径尚未实现。
- 调度器核心和时间模块已经通过 `kt_port_*`/`kt/time_port` 与架构解耦；宿主 APIC、
  异常、诊断和 latency 状态在 `struct host_cpu`。运行时 `struct kt_cpu` 的
  `self`/`cpu_index`/`online`/`need_resched` 分别由 `kt_sched_cpu_bind()`、
  `kt_sched_cpu_set_online()`、`kt_sched_request_resched()` 维护。tick 计数、虚拟定时器
  和 hrtimer 队列由独立 `kernel/time/` 模块拥有，硬件时钟读取、one-shot 编程和定时器
  中断入口在 `port/x86_64/time_port.c`。任务/栈/ext 暂保留静态池。公共 API 已
  统一到 `include/kt/`、`kt_`/`KT_` 命名空间；porting contract 见
  [docs/porting.md](porting.md)。
- 低地址 `0x7000..0x7FFF` 被 AP trampoline/mailbox 占用；未来分配器必须避开。
- GDT/页表/IDT 目前是共享的全局结构；没有每 CPU 的 TSS 或页表。
- 调度器当前有 RT、fair 与 idle 三个类；fair 是简化的 weight+vruntime，RT
  支持 1..99、FIFO/RR 和 `rt_mutex` PI；没有 EEVDF、nice 完整映射、cgroup、
  RT throttling、DEADLINE、RT 负载均衡或 RT 组调度。类优先级表是编译期静态表，
  替换策略需要重编。每 CPU 独立 fair runqueue 和 RT per-priority 队列；7c 只
  实现 fair pinned/unpinned 的简单 weight_sum+nr 负载均衡、创建/唤醒放置和
  idle pull。RT 任务 pinned，effective-RT 任务和 rt_mutex 等待者拒绝 affinity
  迁移。没有 NUMA、工作窃取、CPU hotplug；负载是临时扫描，不是每 CPU 维护的
  O(1) 指标。
- `kt_task_create()`/`kt_task_create_on()` 默认 pinned；`kt_task_create_unpinned()` 或
  `kt_task_set_affinity(task, KT_CPU_AFFINITY_ANY)` 解除绑定，`cpu.affinity` 始终是
  具体当前 CPU。`kt_task_set_affinity()` 支持 READY/BLOCKED off-CPU 的 exact CPU
  迁移、pin/unpin、在 RUNNING 任务上只改 pin 策略；NEW/DEAD 任务直接返回 false；
  RUNNING 改绑到其他 CPU 仍返回 false。RUNNING 任务自动迁移仍未实现；READY 在上下文保存未签收期间由
  `cpu.switching_out` 保护，next 任务 `kt_sched_finish_switch()` 签收后才可迁移；
  该窗口内 READY/BLOCKED 的 exact CPU 迁移返回 false，调用者需重试/等待签收。
  vruntime 是每 CPU 的域：READY 迁移按目标 CPU floor 重新钳制；BLOCKED 迁移
  把 sleepq 和剩余 timeout 移到目标 CPU tick 域。timer 超时唤醒在本地 CPU
  入队；wait queue 显式唤醒会做放置，idle pull 可在源 CPU 仍有其他 runnable
  时再迁移。阶段 8 起，effective-RT 任务和正在 rt_mutex 中等待的任务在
  `kt_task_set_affinity()` 入口直接返回 false（不做 RT 迁移，也不迁移 PI 图里的
  等待节点）。阶段 2–6 的单核验收仍限定 SMP=1/CPU0；阶段 1a 的 AP 保持 direct
  idle。
- 上下文切换本身只保存 callee-saved GPR/RSP；不保存 FPU/SIMD。调度器在公共
  入口保存/恢复调用点的中断 flags；timer trap 的 RFLAGS 由 trap frame/IRETQ
  恢复。新任务以 IF=1 启动；任务入口可以返回（等价 `kt_task_exit(0)`），也可以
  显式 `kt_task_exit(status)`。DEAD 只是僵尸，必须通过 `kt_task_join()` 显式回收。
- 任务池和栈都是静态的（`MAX_TASKS=16`）；CPU0 的 idle task 就是 boot task
  （使用 boot stack），AP 使用各自的静态 idle task 和 AP 栈。任务槽分配、
  joiner claim 和回收由全局 `task_pool_lock` 串行化；生命周期验收包含
  SMP=4/8 下多 CPU 并发创建/join、两个 joiner 竞争同一 DEAD 目标、池耗尽与恢复。
- 任务生命周期限制：未 join 的 DEAD 槽不参与分配；没有父任务关系、自动
  reaper、join 超时/取消、引用计数或 generation，join 后旧指针失效；由于
  没有 generation，旧指针指向的槽位被新任务复用后调用 kt_task_join() 存在 ABA
  风险，调用者必须丢弃旧指针。同一目标只有一个 joiner。退出时不自动释放普通
  mutex/wait 对象，持有 rt_mutex 会 panic；普通 mutex 持有状态没有集中计数，
  无法自动检测。
- 时间基准/定时器：高精度路径依赖 invariant TSC 和 CPUID TSC-deadline；不满足时
  退回周期 1 kHz，`kt_task_sleep_until_ns()` 退回 tick sleep。当前仍没有 tickless、
  timer wheel；wait queue/mutex 的 timeout 仍按 tick，只有显式
  `kt_task_sleep_until_ns()` 使用 hrtimer。相对 tick 超时使用 32-bit 半区间
  wrap-safe 比较，`kt_task_sleep_ticks()`/`kt_wait_queue_wait()` 的 ticks/timeout_ticks
  必须小于 2^31。活跃 hrtimer 任务在 BLOCKED 期间不迁移；
  高精度睡眠、tick 和调度共享 same CPU timer，ISR 仍只取本地 `rq_lock`。
  阶段 1a/2/3 selftest 和阶段 2–6 的单核 AP 路径不启用 AP timer。
- 等待队列和 mutex 已做 SMP=2/4/8 的真实跨 CPU 验收，但一个任务仍只有一个
  `links.wait`，同一时刻只能挂在一个 wait queue 或 mutex 等待表上；mutex 不支持
  递归、PI、超时或乐观自旋；wait queue 回调必须短小且不能睡眠/再取锁。
  timer tick 不获取 wait queue/mutex 锁；被超时唤醒的任务在重新运行后才会
  从 wait queue 摘除残留的 `links.wait`。
- console 使用正式 irqsave spinlock（本地关中断 + `kt_preempt_disable`），
  一次公共输出调用串行化；锁不可重入，timer/IPI ISR 不得打印。异步
  log/ring buffer 仍是更后面的可选演进。
- `rt_mutex` 已实现 owner/waiter 优先级继承和最多 32 层 PI 链，但使用一个全局
  PI 锁，且没有等待超时、递归锁检测、死锁检测或 owner 退出自动释放；每个任务
  同一时刻只能等待一个 rt_mutex。普通 `mutex`/wait queue 仍不做 PI。NORMAL
  owner 在提升期间不推进 fair vruntime，恢复 fair 时沿用提升前的值。RT 任务
  不参与负载均衡；没有 RT throttling，FIFO RT hog 可以无限占用 CPU；也没有
  DEADLINE、cgroup RT 或 RT 优先级设置 API。
- 延迟观测目前是常开的 per-CPU 统计（wake→run、tick_gap、timer IRQ、switch
  计数），由 `test-perf` 读取；没有 `/proc`/tracefs 接口，也没有真实
  IRQ-off/preempt-off 区间 trace；tick_gap 只是近似。统计进入 wake/run/tick/
  switch 热路径，基线数字包含这部分开销。
- spinlock/preempt 语义已用跨 CPU 共享计数、跨 CPU mutex 和 SMP=2/4/8 验收；
  仍没有 `spin_trylock`、锁顺序检查或 ticket lock 公平性。普通 mutex/wait queue
  不做 PI；`rt_mutex` 有 PI。当前锁顺序契约是 condition mutex/waitqueue lock ->
  target `rq_lock`，以及 `rt_mutex_pi_lock -> rq_lock`；timer 只取本 CPU
  `rq_lock`。
- 未引入 `preempt_schedule_depth`：当前调度入口在 IF=0 下进入
  `kt_sched_schedule()`，状态由 per-task `preempt_count`、本地 IF 和每 CPU
  `rq_lock` 保护；后续更复杂的抢占入口可能需要补 per-task depth。

## 构建、运行与测试

要求：`gcc`、GNU `make`、`qemu-system-x86_64`（q35 + KVM）、Python 3、
`/dev/kvm`（当前用户需在 `kvm` 组）。

```bash
make                       # 构建 build/smp1/kernel.bin（默认 SMP=1）
make run SMP=4             # 交互运行，串口在 stdio；Ctrl-A x 退出 QEMU
make test SMP=4            # 阶段 1a 全量 selftest
make test-phase2           # 阶段 2 手工 task switch（必须 SMP=1）
make test-phase3           # 阶段 3 协作式调度器（必须 SMP=1）
make test-phase4           # 阶段 4 timer/trap 抢占 + console 锁（必须 SMP=1）
make test-phase5           # 阶段 5 spinlock/preempt_count（必须 SMP=1）
make test-phase6           # 阶段 6 block/wait/mutex（必须 SMP=1）
make test-smp SMP=4        # SMP bridge（SMP>=2；也可 2/8）
make test-smp-matrix       # 默认 SMP=2,4 依次跑 SMP bridge
make test-fair             # 阶段 7a fair 权重/vruntime（必须 SMP=1）
make test-class-coexist    # fair/RT 调度类共存（含 RT FIFO/RR）与 idle 回退（任意 SMP）
make test-affinity SMP=2   # READY/BLOCKED kt_task_set_affinity（必须 SMP>=2）
make test-phase7a          # fair + affinity 两个验收
make test-balance SMP=4    # 7c：unpinned 放置/唤醒/idle pull（必须 SMP=4）
make test-balance-stress SMP=4  # 7c：多轮迁移压力（SMP>=4；也可 8）
make test-phase7c          # balance + stress(SMP=4/8)
make test-phase7           # 阶段 7 全部验收（fair/affinity/smp/balance/stress）
make test-perf             # 阶段 8a fair 高精度延迟基线（SMP=1/4，CPU0）
make test-rt               # 阶段 8 RT：order/wake/mutex/mutex-smp/rt-perf
make test-rt-order         # RT 优先级、FIFO、RR（SMP=1）
make test-rt-wake          # 同 CPU self-IPI 立即唤醒（SMP=1）
make test-rt-mutex         # 普通 mutex 反转对照、rt_mutex PI 与 PI 链（SMP=1）
make test-rt-mutex-smp     # SMP=4 跨核 rt_mutex PI
make test-rt-perf          # RT FIFO 1 ms deadline 性能（SMP=1/4，CPU0）
make test-task-exit        # 任务 DEAD/exit/join/槽回收（任意 SMP；建议 1/4）
make test-task-exit-matrix # SMP=1 和 SMP=4 各跑一次生命周期测试
make test-review           # 全部 review 套件（SMP=1/2/4/8，14 次 QEMU 启动）
make check-core-portability # 静态检查：任务/调度/锁核心不得直接引用宿主架构接口
make test-review-units     # review: 纯 helper 单元检查（SMP=1）
make test-review-core      # review: string/atomic/preempt/trap/printf（SMP=1）
make test-review-timebase  # review: TSC/hrtimer 边界（SMP=1）
make test-review-wait      # review: waitqueue/mutex 边界（SMP=1）
make test-review-fair      # review: weight/vruntime 边界（SMP=1）
make test-review-rt        # review: PI/requeue/RR 边界（SMP=1）
make test-review-affinity  # review: affinity/PI 守卫（SMP=2/4）
make test-review-timeout   # review: 定时等待迁移（SMP=2/4）
make test-review-lifecycle # review: 并发池/join/执行域扩展（SMP=4/8）
make test-review-races     # review: enqueue/wake 与迁移竞争（SMP=4/8）
make test-matrix           # SMP=1,2,4 依次跑阶段 1a 的 selftest
make clean
```

`make run` 会启动所有 CPU：每核打印自己的 APIC ID，BSP 打印 online 总数；
normal 模式下每个 AP 也会初始化 scheduler/idle/timer，随后所有核进入 idle
（`sti; hlt`）；没有 selftest 时不会主动退出。

`make test` 通过 cmdline 中的 `selftest=boot-serial` 触发阶段 1a 验收，要求：

- 每个 CPU 打印自己的 `cpu <n>: online apic_id=<id>` 行，APIC ID 互不重复；
- 串口日志包含：
  `smp: online=N/N`、`TEST PASS: smp-online`、`TEST PASS: per-cpu`、
  `TEST PASS: interrupts`、`TEST PASS: ipi`、`TEST PASS: idle`、
  `TEST PASS: boot-serial`；
- 内核通过 QEMU `isa-debug-exit` 以状态 0 结束，QEMU 进程退出码必须为 1；
- 不能包含 `PANIC:`；任何超时、异常退出、panic 或缺少预期输出都判 FAIL。

`make test-phase2` 通过 cmdline 中的 `selftest=task-switch` 触发阶段 2 验收，
要求：

- `task: switches=20 callee_checks=20`；
- `TEST PASS: callee-saved`、`TEST PASS: stack-canary`、`TEST PASS: task-switch`；
- 每个 CPU（`SMP=1`）的 online 行；QEMU 退出码为 1；不能有 `PANIC:`。

`make test-phase2` 的 Makefile 会显式拒绝 `SMP!=1`。阶段 1a 的
`selftest` 判定主要使用计数器（online/self_ok/ipi_count/idle_count）；
时间只用于启动延时和失败超时，不是用“等 N 毫秒”作为正确性依据。

`make test-phase3` 通过 cmdline 中的 `selftest=sched` 触发阶段 3 验收，
要求：

- `TEST PASS: list`：list 的构造、插入、删除、遍历和 `kt_list_node_parent`；
- 空 runqueue 时 `current` 保持 idle task，输出 `TEST PASS: sched-idle`；
- 4 个 worker 任务各运行 5 次，输出 `sched: tasks=4 rounds=5`；
- `TEST PASS: sched-no-timer`：LAPIC timer 仍 masked，且测试结束时 IF=0；
- `TEST PASS: sched-round-robin`、`TEST PASS: sched`；
- worker 结束前校验队列长度、非当前 worker 的 READY/队列成员关系、boot/idle task
  的 READY/不在队列、各任务栈 canary；
- 每个 CPU（`SMP=1`）的 online 行；QEMU 退出码为 1；不能有 `PANIC:`。

`make test-phase3` 同样在 Makefile 中显式拒绝 `SMP!=1`。

`make test-phase4` 通过 cmdline 中的 `selftest=preempt` 触发阶段 4 验收，
要求：

- 两个从不调用 `kt_sched_yield()` 的 worker 都被 timer 抢占并推进；
- `TEST PASS: timer-irq`、`TEST PASS: preempt-no-yield`、
  `TEST PASS: trap-return-sched`、`TEST PASS: console-lock`、
  `TEST PASS: phase4`；
- `CONSOLE-A-...` 和 `CONSOLE-B-...` 各 2048 位数字的长行在串口日志中作为
  完整行出现（`--expect-regex`），验证 console 锁在 timer 抢占下不被拆开；
- 每个 CPU（`SMP=1`）的 online 行；QEMU 退出码为 1；不能有 `PANIC:`。

`make test-phase4` 也在 Makefile 中显式拒绝 `SMP!=1`。harness 新增
`--expect-regex` 用于对 CRLF 归一化后的日志做多行 regex 检查。

`make test-phase5` 通过 cmdline 中的 `selftest=locks` 触发阶段 5 验收，
要求：

- A 持普通 spinlock 5 个 timer tick：`timer_ticks` 前进，但 B 没有运行；
  `kt_preemptible()` 在锁内为 false；
- A 解锁后 `kt_preempt_enable()` 消费 pending `need_resched` 并调度 B；
- B 持 irqsave spinlock 忙等 10 ms：`timer_ticks` 不变；解锁后 pending
  timer IRQ 触发 trap 返回并切回 A；
- `TEST PASS: spinlock-normal`、`TEST PASS: spinlock-irqsave`、
  `TEST PASS: preempt-count`、`TEST PASS: preempt-enable-sched`、
  `TEST PASS: phase5`；
- 每个 CPU（`SMP=1`）的 online 行；QEMU 退出码为 1；不能有 `PANIC:`。

`test-phase5` 同样显式拒绝 `SMP!=1`；测试文件用编译期断言要求
`kt_spinlock_t` 只包含 lock word。原始日志：`docs/logs/phase5-locks-smp1.log`。

`make test-phase6` 通过 cmdline 中的 `selftest=block` 触发阶段 6 验收，
要求：

- `kt_wait_queue_wait()` 在 false 条件上按 tick 超时返回，`kt_task_sleep_ticks()`
  也按 tick 返回；
- "wake before schedule" 的两个路径（`kt_task_block()` 取消与调度器
  `cpu.wake_pending` 处理）均不丢唤醒；
- 128 轮交替生产者/消费者不丢唤醒（`kt_wait_queue_signal_all()`/等待）；
- 两个 worker 用 mutex 保护 read-yield-write 计数，最终计数为 128；
- 标记：`TEST PASS: wait-queue`、`wait-timeout`、`sleep-tick`、
  `wake-before-block`、`lost-wakeup`、`mutex`、`phase6`；
- 每个 CPU（`SMP=1`）的 online 行；QEMU 退出码为 1；不能有 `PANIC:`。

`test-phase6` 同样显式拒绝 `SMP!=1`。原始日志：
`docs/logs/phase6-block-smp1.log`。

`make test-smp` 通过 cmdline 中的 `selftest=smp` 触发 SMP bridge 验收，Makefile
要求 `SMP>=2`；`test-smp-matrix` 默认依次跑 SMP=2 和 SMP=4，SMP=8 可手动跑
（本阶段已额外验证）。要求：

- `smp: online=N/N`，每个 CPU 的 online 行；
- `smp: kt_cpus=N stress=... mutex=... resched1=...` 统计行；
- `TEST PASS: smp-affinity`：每 CPU 一个 pinned stress worker 和 CPU0 controller，
  worker 在入口校验 `kt_sched_current()->cpu.affinity == this_cpu()->cpu_index`；
- `TEST PASS: smp-spinlock`：每 CPU 用普通 spinlock 累加共享计数，最终计数等于
  `N × 20000`；
- `TEST PASS: smp-ipi-wake`：CPU1 的 wake worker 真正进入 BLOCKED 且 off-CPU 后，
  CPU0 才 signal；CPU1 的 `resched_ipi_count` 必须增加，worker 随后完成；
- `TEST PASS: smp-mutex`：两个 CPU 上的 worker 在 mutex 内做 read-yield-write，
  最终计数等于 `2 × 128`，并检查 mutex owner/waiter/lock 一致；
- 还检查每 CPU timer tick 非零、idle/task 栈 canary、controller 当前上下文和
  AP/LAPIC timer 状态；
- 标记：`TEST PASS: smp-affinity`、`smp-spinlock`、`smp-ipi-wake`、`smp-mutex`、
  `smp`；QEMU 退出码为 1；不能包含 `PANIC:`。

`make test-fair` 通过 `selftest=fair` 触发阶段 7a fair 类验收，Makefile 要求
`SMP=1`。要求：

- 无 fair 任务时输出 `TEST PASS: fair-idle`，调度器保持 idle 类；
- controller 建 3 个 fair worker，权重 A:B:C = 1024:2048:1024，睡 200 tick；
  读取 `runtime_ticks`，校验三者非零、B/A 约 2、C/A 约 1；
- `TEST PASS: fair-class`、`fair-weight`、`fair-no-starve`、`fair`；
- 动态行 `fair: window=N a=... b=... c=...`；QEMU 退出码 1；无 `PANIC:`。

`make test-class-coexist` 通过 `selftest=class-coexist` 验证调度类创建与共存，
支持 `SMP=1/2/4/8`。当前 API 的创建能力是：`kt_task_create*()`/`kt_task_create_rt*()` 保留原有
便捷入口，`kt_task_create_kthread()` 通过显式 `struct kt_task_attr` 创建 fair/RT
kernel-thread 任务；idle 类是每 CPU 的 boot/AP idle
任务，不是通用创建 API 可以动态创建的任务。测试先在 CPU0 上完成一轮本地测试，
再依次为每个 AP 创建一个 RT99 控制任务；每个 AP 在自己的 CPU 上完成同样的
本地测试后退出并被 CPU0 join。AP 测试串行执行，避免同时创建所有 CPU 的任务
而耗尽静态任务池。每个 CPU 检查：

- 同一 CPU 上同时排队一个 fair、一个 RT FIFO 80、一个 RT RR 60 任务，确认
  三者的 `sched.class` 与 RT 策略/优先级正确，且 fair runq 与 RT bitmap 同时非空；
- 控制器释放 CPU 后，运行顺序必须是 RT FIFO 80、RT RR 60、最后 fair；
- 所有非 idle 任务阻塞后，该 CPU 的 boot/AP idle 任务（idle 类）确实运行；
- 标记：`TEST PASS: class-create`、`class-coexist`、`class-order`、`class-idle`
  在每个 CPU 上输出一次，最后输出 `TEST PASS: sched-classes`；每个 CPU 的
  动态行为 `sched-classes: cpu=N order=1,2,3 idle_delta=N`，最后汇总结论为
  `sched-classes: kt_cpus=N/N order=1,2,3`。

`make test-affinity` 通过 `selftest=affinity` 触发 READY/BLOCKED affinity 验收，
要求 `SMP>=2`（本次验证 SMP=2/4/8）。要求：

- controller 是 RUNNING 任务，`kt_task_set_affinity(controller, other_cpu)` 和无效
  CPU 必须返回 false 且不改 affinity；
- READY worker 先排在 CPU0 runq，迁移到 CPU1 后检查目标 IPI 计数增加并被
  调度到 CPU1 执行；
- BLOCKED worker 在 CPU1 上带 tick 超时阻塞，迁移到 CPU0 后校验 sleepq/
  剩余 timeout 的 tick 域重基，并在 CPU0 超时醒来；
- 标记：`TEST PASS: affinity-running-reject`、`affinity-ready`、
  `affinity-blocked`、`affinity`；动态行
  `affinity: kt_cpus=N timeout_ticks=... resched1=...`；QEMU 退出码 1；无 `PANIC:`。
- `make test-phase7a` 依次跑 `test-fair SMP=1` 和 `test-affinity SMP=2`。

`make test-balance` 通过 `selftest=balance` 触发阶段 7c 功能验收，Makefile 要求
`SMP=4`。要求：

- 4 个 CPU 上各有一个 pinned fair hog，其中 CPU2 的 weight=1024、其余为
  4096；32 个连续的 unpinned probe 必须按 weight_sum 初始放置到 CPU2，覆盖
  上下文切换窗口中 current/next 尚未发布的负载扫描；
- 4 个 unpinned worker 在 spawn barrier 前的创建放置覆盖 CPU0..3（mask=0xF）；
- 3 个 pinned hog（CPU3）和 1 个 pinned guard（CPU2）在运行循环中持续检查
  `cpu.pinned`/`cpu.affinity`/当前 CPU；
- CPU3 上的 waiter 阻塞并 unpin 后由 controller signal，唤醒放置必须选唯一
  空闲的 CPU1；
- CPU1 的 pinned blocker 阻塞后，CPU0 仍有 2 个 unpinned READY 任务；CPU1 的
  idle loop 必须主动拉取一个任务，而不是等 tick；
- RUNNING controller 的 `KT_CPU_AFFINITY_ANY`/当前 CPU 重新绑定不移动任务；
- 检查 lock/class/canary 并输出动态行 `balance: spread=4 wake_cpu=1 pull_cpu=1`；
- 标记：`TEST PASS: balance-weight-placement`、`balance-spread`、`balance-pinned`、
  `balance-wake-placement`、`balance-idle-pull`、`balance`；QEMU 退出码 1；
  无 `PANIC:`。

`make test-balance-stress` 通过 `selftest=balance-stress` 触发阶段 7c 迁移压力，
要求 `SMP>=4`（本次验证 SMP=4/8）：

- 8 个 unpinned worker + 4 个 pinned anchor（CPU0..3）+ CPU0 controller，
  spawn barrier 后进入 64 轮；
- 每轮开始时所有 worker 必须都已经 BLOCKED，controller 一次唤醒全部；等待恰好
  `N=8` 个 done（多一个或丢一个都会导致 wait 超时/泄漏检查失败），然后等所有
  worker 再次阻塞后才进入下一轮；
- 统计 worker 实际运行 CPU、动态迁移次数、每轮完成数、canary、anchor 的 pinned
  状态；要求至少 4 颗 CPU 运行过 worker，迁移次数非零；
- 标记：`TEST PASS: balance-stress-pinned`、`balance-stress-migrate`、
  `balance-stress`；动态行
  `balance-stress: kt_cpus=N rounds=64 workers=8 migrations=...`；QEMU 退出码 1；
  无 `PANIC:`。

`make test-phase7c` 依次跑 `test-balance SMP=4`、`test-balance-stress SMP=4` 和
`test-balance-stress SMP=8`；`make test-phase7` 跑阶段 7 的全部验收（fair、
affinity=2/4/8、smp=2/4/8、balance、stress=4/8）。

`make test-perf` 通过 `selftest=perf` 触发阶段 8a 的 fair 高精度基线。它要求
TSC 时间基准和 LAPIC TSC-deadline one-shot 可用（否则 panic），并让 CPU0 上的
fair main 与 fair hog 一起运行：main 做 1 ms 绝对 deadline，100 warmup + 2000
samples。要求：

- 启动日志有 `time: counter=...MHz source=...` 和 `timer: mode=one-shot`；
- 动态行 `perf: class=fair period=1000000 ...`；测试硬性检查 2000 个样本、
  2000 个 timer IRQ 样本和 `hog_iters` 非零，`overruns/early` 在结果中报告。
  当前保存基线为 `overruns=0 early=0`；
- 还有 `perf: timerirq ...`（deadline→ISR）和
  `perf: observe wake_n=... wake_min=... wake_avg=... wake_max=...
  tick_n=... tick_avg=... tick_max=... switches=...`；
- 标记：`TEST PASS: perf-clock`、`perf-timerlat`、`perf`；QEMU 退出码 1；无
  `PANIC:`。
- `test-perf` 把 AP 留在 direct idle，避免多核中断噪声；可以指定
  `SMP=1` 或 `SMP=4`，measured task 仍在 CPU0。结果包含常开观测开销。

`make test-rt` 是阶段 8 的 RT 总验收，依次跑 6 个 QEMU 测试：

- `test-rt-order SMP=1`：控制器 RT99 在 CPU0 安排 RT80/RT20、两个 FIFO50、
  两个 RR50 与 fair hog。要求优先级顺序为 80 后 20、FIFO 任务在 5 个 tick 内
  不被 tick 调度（`trap_sched_delta=0`）且同优先级 B 不运行、RR 在
  `rt_slice=10` 后轮转（`rr_elapsed_ticks=10`）；标记
  `TEST PASS: rt-priority`、`rt-fifo`、`rt-rr`、`rt-order`。
- `test-rt-wake SMP=1`：fair waker 在对齐 tick 后关中断唤醒 RT80 worker；
  worker 记录自己运行时的 tick。`signal_tick == worker_tick` 证明 self-IPI
  在同一个 tick 内抢占 fair waker，而不是等下一 tick；标记
  `TEST PASS: rt-wakeup-preempt`、`rt-wake`。
- `test-rt-mutex SMP=1`：先让普通 mutex 的 NORMAL owner 被 RT40 medium 延迟
  20 tick，验证普通 mutex 不提升优先级；再让 rt_mutex 的 NORMAL owner 在
  RT80 waiter 阻塞后继承 80、跑过 RT40 medium（owner 记录 `pi=80`、
  medium_loops=0）；最后验证 H(80) -> M(60) -> L(50) 两级 PI 链在 RT65
  medium 存在时传播，L/M 均记录 80；标记
  `TEST PASS: rt-mutex-ordinary-inversion`、`rt-mutex-pi`、
  `rt-mutex-pi-chain`、`rt-mutex`。
- `test-rt-mutex-smp SMP=4`：L 在 CPU1、H 在 CPU2；L 持有 rt_mutex 并睡眠，
  H 阻塞后 L 的 `pi.priority` 变为 80，CPU1 上的 RT40 medium 无法阻止 L
  被唤醒后释放锁，H 在 CPU2 最终取得锁；标记
  `TEST PASS: rt-mutex-smp-pi`、`rt-mutex-smp`。
- `test-rt-perf SMP=1/4`：与 `test-perf` 相同场景，但 main 为 RT FIFO 80，
  hog 仍为 fair。输出 `perf: class=rt-fifo ...`、timerirq 和 observe 行；
  标记 `TEST PASS: rt-perf-clock`、`rt-perf-timerlat`、`rt-perf`。结果包含
  常开观测开销，尾部受 QEMU/KVM 宿主抖动影响明显。

每个目标都检查 CPU online 行、串口标记和动态数据行；任何 `PANIC:`、
`TEST FAIL`、超时或非 PASS 退出码都算失败。`make test-rt` 的目录中会保留
各子测试的串口日志。

`make test-task-exit-matrix` 依次跑 SMP=1 与 SMP=4 的 `selftest=task-exit`，
验收任务生命周期：

- SMP=1 时 worker 与 controller 都在 CPU0；SMP=4 时 controller 在 CPU0、
  worker 在 CPU1，覆盖跨 CPU 的 switch-out 签收、exit.done 唤醒和回收。
- 要求 `TEST PASS: task-join-invalid`（self/idle join 返回 false）、
  `task-exit-entry-return`（入口返回 status 0）、`task-exit-status`（显式
  `kt_task_exit(42)`）、`task-join-blocking`（目标睡眠后退出，join 等其签收）、
  `task-exit-zombie`（先死亡再 join）、`task-exit-pool-reuse`（64 轮超过
  `MAX_TASKS` 的创建/回收）和 `task-exit`。
- 汇总之行分别为
  `task-exit: worker_cpu=0 created=68 reaped=68 reuse=64`（SMP=1）和
  `task-exit: worker_cpu=1 created=68 reaped=68 reuse=64`（SMP=4）。
- 生命周期测试额外连续跑 10 次 SMP=4 均通过；最终 clean 回归包含既有 26 次
  启动与新的 2 次 lifecycle 启动，共 28/28 PASS。

## Commit 审查（review）

审查范围是 `420b141..ad05b0b` 的 19 个提交。最终状态：

- 新增 10 个 `tests/review_*` 目标和 74 个静态 `TEST PASS` 标记；源码静态
  标记总数从 74 增至 148（2 倍）。`make test-review` 跑 14 次 QEMU 启动；
  完整 clean 回归为 28 次基线 + 14 次 review = 42/42 PASS，串口日志去重后
  有 152 个实例化标记（基线 `%s` 格式标记展开成多个具体 perf/rt-perf 标记）。
- F1：BLOCKED 定时等待者在迁移后仍用旧 CPU 的绝对 tick 截止时间（确定性复现）。
- F2–F5：affinity 守卫、PI boost、权重更新和 `kt_sched_unblock` 目标选择在
  取 rq 锁前读取的状态可能被并发迁移/PI 改变。
- F6：`kt_sched_enqueue()` 对 READY-not-queued 任务的解锁目标选择没有在双 rq
  锁下重新验证。
- F7：`kt_sched_unblock()` 在等待者亲和性并发改变时丢弃唤醒；已在 SMP=8 下
  用 `test-review-races` 对旧调度器复现。
- F8：PI boost 在 switch-out 的 `current` 发布窗口里可能看不到真正的 next，
  漏掉必要的 RT 抢占。
- 完整证据、修复提交、残余假设和逐套件标记统计见
  [`docs/review/commit-audit.md`](docs/review/commit-audit.md)。

最终 `make clean` 后的回归命令序列：

```bash
make test-phase7
make test-matrix
make test-phase2
make test-phase3
make test-phase4
make test-phase5
make test-phase6
make test-perf SMP=1
make test-perf SMP=4
make test-rt
make test-task-exit-matrix
make test-review
```

其中 `test-review` 依次运行 units/core/timebase/wait/fair/rt（SMP=1）、
affinity/timeout（SMP=2/4）、lifecycle/races（SMP=4/8）。每个 review 目标
都验证静态标记、CPU online 行和 `RESULT: PASS`，任何 `PANIC:`/`TEST FAIL`
均视为失败。

## 后续非 RT 修复

本轮对 waitqueue、fair、抢占、console 和生命周期契约的后续审查修复（均已在
main 上带回归验证）：

- **stale wait_node 吞唤醒**：已超时但尚未运行的等待者会保留 wait 节点；
  `kt_wait_queue_wake_one()` 现在跳过已 READY 的 stale 节点，直到真正唤醒一个
  BLOCKED 等待者；`kt_task_unblock()`/`kt_sched_unblock()` 返回本次是否新增唤醒。
  回归：`test-review-wait` 的 `review-wait-stale-timeout`。
- **fair yield 不轮转**：显式 `kt_sched_yield()` 的 fair 任务现在通过抬高
  vruntime 排到同 CPU 其他可运行 fair 任务之后。回归：`test-review-fair` 的
  `review-fair-yield`。
- **切换窗口负载漏计**：`struct kt_cpu` 记录已选出但尚未成为 current 的
  `next_task`，负载扫描按 current/next_task/runq 去重；修复 CPU 在切换窗口
  短暂显示为空载、权重放置偶发选错 CPU 的问题。回归：`test-balance` 的 32
  轮 `balance-weight-placement`。
- **preempt 快照竞态**：`kt_preempt_disable()`/`kt_preempt_enable()`/`kt_preemptible()`
  在短暂关中断下读写 per-CPU current/preempt_count/need_resched；
  `kt_preempt_enable()` 在计数归零且调用方 IF 开启时保持关中断完成调度，再恢复 IF。
- **console 越界读**：格式串在 `%l`/`%z` 等长度修饰符处结束时不再越过终止符；
  `test-review-core` 增加 `rvfmt-tail-l`/`rvfmt-tail-z` 回归。
- **生命周期/时间契约**：`kt_task_join()` 文档明确槽位复用后的指针 ABA 风险；
  `kt_task_sleep_ticks()`/`kt_wait_queue_wait()` 明确 tick 超时必须小于 2^31。

## 架构无关运行时与 port 层

任务、调度和锁核心现在只依赖通用头文件，不直接包含
`arch/x86_64/`、`include/trap.h` 或 `include/lapic.h`，也不再直接调用
`arch_irq_*`、`this_cpu()`、`lapic_send_ipi()` 或上下文切换汇编。

- 新增 `include/kt/kernel_port.h`：核心需要的架构端口（IRQ 保存/恢复、当前 CPU、
  IRQ 上下文查询、上下文切换/首次运行上下文、reschedule IPI、启动栈）。
- 新增 `include/kt/kernel_cpu.h`：核心使用的每 CPU 调度状态；`include/cpu.h` 变成
  x86_64 宿主兼容头，负责把 `this_cpu()`、启动接口、`struct host_cpu` 和宿主
  CPU bring-up 暴露给当前集成代码与测试。
- 宿主 APIC、异常/IRQ 计数、诊断和 latency 状态已从运行时 `struct kt_cpu` 移到
  `struct host_cpu`；宿主通过 `host_this_cpu()`/`host_cpu_of()` 访问。
- 独立时间模块位于 `kernel/time/`：`kernel/time/time.c` 负责时钟换算和回退，
  `kernel/time/timer.c` 拥有每 CPU tick 计数、虚拟定时器和 tick/hrtimer 事件，
  `kernel/time/hrtimer.c` 拥有每 CPU hrtimer 队列。时间状态放在
  `kernel/time/time_internal.h` 的 `struct time_cpu`，不再寄居调度器 `struct kt_cpu`。
- 新增 `include/kt/time_port.h` 与 `port/x86_64/time_port.c`：硬件时钟探测/读取、
  one-shot/periodic 定时器编程和定时器中断入口留在 port；时间模块不包含
  arch/trap/lapic 头。latency 观测实现移到宿主侧 `driver/latency.c`。
- 新增 `port/x86_64/kernel_port.c`：x86_64 参考 port。上下文切换、IRQ、IPI、
  boot/idle 栈等接口都在这一个文件中适配到现有 x86_64 实现。
- `kernel/task.c`、`kernel/task_ext.c`、`kernel/sched/*.c`、
  `kernel/locking/*.c` 已不再直接包含 x86/trap/lapic 头或调用架构入口，需要的
  操作统一走 port 接口；`sp` 偏移 0 等 x86_64 约束已移入 x86_64 port/上下文
  切换实现。
- 新增 `kernel/kernel_cpu.c`，由运行时持有 `kt_cpus[KT_MAX_CPUS]` 数组；宿主通过
  `kt_sched_cpu_bind()` 绑定运行时 CPU，再配置 `kt_port_this_cpu()` 基址。
- 宿主对运行时每 CPU 状态的写入统一走事件 API：`kt_sched_cpu_bind()`、
  `kt_sched_cpu_set_online()`、`kt_sched_request_resched()`；trap 返回路径通过
  `kt_sched_need_resched()` 查询待处理的重调度请求。时间模块在真实 tick 上调用
  `kt_sched_tick_event()` 进入调度侧处理。
- 公共 API 命名空间已统一：公共头位于 `include/kt/`；导出函数、类型和全局对象
  使用 `kt_` 前缀，常量/宏使用 `KT_` 前缀。基础类型适配头 `include/kt/types.h`
  保留标准类型名和 `NULL`/`true`/`false`/`offsetof` 等通用基础名，模块自有属性/
  工具宏使用 `KT_` 前缀。宿主兼容头、宿主服务和参考 port 保持宿主命名。

完整的 port API、宿主必须交付的 tick/trap/IPI/idle 事件、当前时间/内存依赖和
后续拆分计划见 [docs/porting.md](porting.md)。

## 任务执行域扩展（kt_task_ext）

任务执行域与调度策略独立：`task.sched` 继续描述 fair/RT/idle 调度信息，
`task->ext` 指向执行域扩展（见 [include/kt/task_ext.h](include/kt/task_ext.h)，
默认 kernel-thread ops 与初始化位于 [kernel/task_ext.c](kernel/task_ext.c)）。

- 当前实际创建的域只有 `KT_TASK_DOMAIN_KTHREAD`：boot、AP idle 和所有普通任务
  在初始化时挂显式 `kt_kthread_ext`。`KT_TASK_DOMAIN_UTHREAD`/`KT_TASK_DOMAIN_VCPU`
  的 `kt_uthread_ext`/`kt_vcpu_ext` 结构已预留，但没有创建入口。
- [include/kt/task.h](include/kt/task.h) 新增 `struct kt_task_attr` 与
  `kt_task_create_kthread(entry, arg, attr, name)`，把 CPU/绑定、fair/RT 策略和
  RT 优先级从执行域创建中拆出。RT 任务当前要求 pinned 且优先级为 1..99，
  fair 任务优先级必须为 0；`kt_task_create()`/`kt_task_create_on()`/
  `kt_task_create_unpinned()`/`kt_task_create_rt*()` 仍作为便捷入口保留。
- 生命周期扩展：`kt_task_exit()` 在发布 DEAD 之前调用 `ops->detach(task)`，用于
  从 owner 列表摘除；`kt_task_join()` 在 `exit.done` 已发布、槽位尚未复用前，
  在不持有 `task_pool_lock` 的回收者上下文调用 `ops->release(ext)`。两个回调
  都可为 NULL；普通 kthread 没有额外清理，因此没有为每个普通任务增加动态
  分配。
- 扩展只保存执行域标识、ops 和少量域状态指针；地址空间/FPU/用户上下文、VM
  和 guest 状态、process/vcpu 引用计数等放在各自 owner 对象中。trap/VM-exit
  分派钩子留待 user thread/vCPU 真正接入时再定义。
- 回归：`test-review-lifecycle` 的 `review-lifecycle-task-ext` 用 mock extension
  验证 detach 在退出时调用、release 只在 join 时调用、release 回调执行时
  `task_pool_lock` 已释放（IF 已恢复），并覆盖 `struct kt_task_attr` 的 fair unpinned 与
  RT pinned 创建路径。

## 目录

`docs/stage-logs/` 与 `docs/adr/` 是历史记录，保留当时的文件路径；当前源码布局：

```text
docs/TASK_LEARNING_PLAN.md    学习计划
include/                 宿主兼容头（cpu/latency/trap/lapic/console/...）与 arch/x86_64/ 架构原语
include/kt/              可移植模块公共头（config/host/version/kt/kernel_cpu/kernel_port/time_port/sched/sched_class/sched_prio/rt_mutex/task/task_ext/time/timer/hrtimer/list/preempt/spinlock/...）
arch/x86_64/             启动、异常入口、AP trampoline、LAPIC、TSC/PIT 与忙等延迟、task switch、链接脚本、CPU bring-up
port/x86_64/             参考架构端口：IRQ flags、当前 CPU、上下文切换、reschedule IPI、启动栈；time_port.c 提供时钟/定时器硬件
driver/                  串口、console 与 latency 观测
init/                    内核入口与 cmdline/selftest 分派
kernel/                  task.c、task_ext.c、kernel_cpu.c
kernel/sched/            调度状态机、调度类、抢占控制与内部接口
kernel/locking/          spinlock、waitqueue、mutex、mutex_rt
lib/                     string/mem 与 panic
kernel/time/             独立时间模块：时钟换算、tick timer、hrtimer
tests/                   selftest 任务（task/sched/preempt/lock/wait/smp/class_coexist/fair/affinity/balance/stress/perf/rt_order/rt_wake/rt_mutex/rt_mutex_smp/task_exit/review_*）、portability 检查脚本与 QEMU harness
docs/adr/                设计决策（0001 启动；0002 SMP；0003 console 锁时机；0004 task switch；0005 协作调度；0006 timer/抢占；0007 抢占控制/spinlock；0008 睡眠/等待队列/mutex；0009 SMP 调度基础；0010 fair 调度与 affinity；0011 迁移/负载均衡；0012 时间基准/hrtimer/观测；0013 RT 类/rt_mutex PI；0014 task 状态分组；0015 任务退出/join/槽回收）
docs/review/             commit 审查账本（commit-audit.md）
docs/stage-logs/         阶段日志（实现、失败、修复、观察）
docs/porting.md          架构 port API、宿主事件和当前模块化边界
docs/logs/                    里程碑原始测试日志快照
```

## 当前约定

- 源码布局：`kernel/task.c` 保留任务生命周期与阻塞/睡眠基础，`kernel/task_ext.c`
  提供执行域扩展的初始化和 kernel-thread 默认 ops，`kernel/kernel_cpu.c` 持有
  运行时每 CPU 数组；`kernel/sched/`
  放调度状态机、调度类与抢占控制（`sched.c` 是状态机核心，`sched_balance.c`
  负责 CPU 放置、亲和性迁移与 idle pull，`sched_rt/fair/idle.c` 是调度类，
  `preempt.c` 是抢占控制）；`kernel/locking/` 放 `spinlock`、`waitqueue`、
  `mutex`、`mutex_rt`。console 在 `driver/`，时间子系统在 `kernel/time/`，入口在
  `init/`，panic 在 `lib/`，CPU bring-up 在 `arch/x86_64/`，x86_64 参考架构
  port 在 `port/x86_64/`。`docs/` 中的历史记录保留当时的旧路径。
- 只支持 x86_64，Ring 0，无用户态；所有内存都是静态的，暂不引入分配器。
  调度器核心已通过 `kt/kernel_port.h` 与 x86_64 解耦，当前参考 port 是 x86_64；
  核心源码不得直接包含 arch/trap/lapic 头或直接调用架构入口。
- 编译关闭 red zone、SSE/MMX/x87，避免内核隐式依赖 FPU/SIMD 上下文。
- 手写汇编只在 `arch/x86_64/`；通用 C 代码不写 inline asm。
- 每 CPU 状态分成三层：可移植调度运行时状态在 `struct kt_cpu`，通过
  `kt_port_this_cpu()`（参考宿主使用 GS 基址）访问；参考宿主的 APIC、异常/IRQ
  计数、诊断和 latency 状态在 `struct host_cpu`，通过
  `host_this_cpu()`/`host_cpu_of()` 访问；时间模块的 tick 计数、虚拟定时器和
  hrtimer 队列在 `struct time_cpu`，通过 `kt_timer_ticks_current()`/
  `kt_timer_ticks_of()` 和 hrtimer 接口访问。current/idle/各调度类队列
  （fair `runq` + RT per-priority 队列）、`rq_lock`/sleepq、
  `need_resched`/`online` 在 `struct kt_cpu`；`irq_depth`/trap/IPI 计数和 latency
  在 `struct host_cpu`；`preempt_count` 必须放在 `struct kt_task`，任务切换后
  跟随任务。
- 每个任务属于一个 `sched.class`（当前 RT、fair 或 idle；NORMAL 被 PI 提升时
  临时进入 RT），并有 `cpu.affinity` 与 `cpu.pinned`。`kt_task_create()`/
  `kt_task_create_on()` 默认 pinned；
  `kt_task_create_unpinned()` 或 `kt_task_set_affinity(task, KT_CPU_AFFINITY_ANY)` 解除绑定；
  `cpu.affinity` 始终是具体当前 CPU。任务状态、`cpu.on_cpu`/`cpu.wake_pending`/
  `cpu.switching_out`、`sched.on_rq`、类队列和 sleepq 归属由所属 CPU 的 `rq_lock` 保护。
  非 idle 的 READY 任务通过 `task.links.run` 挂在对应类的 per-CPU 队列上，
  RUNNING 任务不在队列上，idle task 永不入队；调度器只通过
  `kt_task_switch_raw()` 切换。pinned 任务不自动迁移；unpinned 任务在创建/唤醒
  放置或 idle pull 时按负载移动。BLOCKED 的高精度睡眠任务挂在
  时间模块的每 CPU hrtimer 队列；活跃 hrtimer 任务不迁移，
  `kt_sched_wake_locked()` 负责取消节点。
  任务可变状态按职责分组（见 ADR 0014 与 ADR 0015）：`cpu`（亲和/切换握手）、
  `sched`（类/队列/公平与 RT 记账）、`pi`（rt_mutex PI 图）、`wait`（等待队列/
  tick 超时）、`timing`（hrtimer 截止与观测时间戳）、`links`（run/sleep/wait/
  hrtimer 节点）、`exit`（退出 status、switch-out done、joiner claim）。
  `sp`/栈界、`state`/`preempt_count`、identity（entry/arg/id/name）和执行域
  扩展指针（`ext`）仍在 `struct kt_task` 顶层；`task_init_state()` 集中初始化
  boot、AP idle 和任务池三种来源的公共字段。较早的阶段小节和阶段日志里若有
  旧的扁平字段名，是当时实现快照。
- 执行域通过 `task->ext` 描述：当前普通任务、boot 和 AP idle 都挂显式
  `kt_kthread_ext`；user thread/vCPU 只保留骨架。执行域与 `sched` 的 fair/RT/idle
  策略独立，不能用一个混合的 task type 枚举表达。共享资源 owner（process/VM）
  和 trap/VM-exit 分派将在各自子系统实现。
- 任务生命周期：`kt_task_exit()` 在变为 DEAD 前调用 ext 的 detach，在 `rq_lock`
  下写 `exit.status`/DEAD 后直接调度；下一任务在 `kt_sched_finish_switch()` 签收后
  调用 `kt_task_exit_ready()` 设 `exit.done` 并唤醒 joiner。`kt_task_join()` 在
  `task_pool_lock` 下 claim 目标；等待 `exit.done` 后先在锁外 release ext，
  再重新持锁把槽位复位为 NEW。`task_pool_lock` 串行化槽位分配、claim 和回收。
  entry 返回等价于 `kt_task_exit(0)`；未 join 的 DEAD 任务不回收。
- 调度器用静态优先级表选择类（当前 `RT > fair > idle`），`kt_sched_schedule()` 不写死
  fair 策略。RT 类按优先级 1..99 的 per-CPU FIFO 队列 + bitmap 选择；fair 类按
  vruntime 最小选择；权重默认 1024（范围 1..1048576），
  每个 tick 的 vruntime 增量为 `1024*1024/weight`。入队时将 vruntime 至少钳到
  本 CPU 当前最小可运行 fair vruntime（runq 队首 + 当前 fair 任务），避免长
  睡眠/新任务获得无界低 vruntime；等 vruntime 保持稳定到达顺序。
- 负载均衡只处理 unpinned fair 任务：负载指标是 (weight_sum, nr_running)，
  统计每 CPU 的 fair current + fair runq；`kt_sched_enqueue()`/`kt_sched_unblock()` 选
  最轻 CPU，`kt_sched_balance_idle()` 在 idle loop halt 前主动从忙 CPU 拉一个
  READY victim（源 CPU 至少两个 fair runnable）。`cpu.pinned`、`cpu.on_cpu` 和未签收的
  `cpu.switching_out` 任务不作为迁移对象；timer 超时唤醒保留在本地 CPU。
- TSC 频率在 BSP 启动时标定一次；TSC-deadline 可用时 LAPIC timer 运行在
  one-shot 模式，按 min(下一个 1 kHz tick, 最早 hrtimer) 编程。tick 仍是
  1 kHz；hrtimer-only 中断不进 tick 记账。观测统计在 `struct host_cpu.latency`
  中常开，wake 时间戳在 task 上、在调度器选中时结算。
- `kt_sched_schedule()` 只持有本 CPU 的 `rq_lock` 做决定，释放后才切换；`kt_spin_unlock`
  对旧 current 的 preempt_count 生效，因此必须先释放 `rq_lock`，再发布新的
  `cpu->current`。远端 enqueue/unblock 锁目标 CPU 的 `rq_lock`，设置其
  `need_resched`，必要时发 reschedule IPI（`0xF1`）；不做远端栈/寄存器改写。
  READY 任务的显式改绑（`kt_task_set_affinity()`）和自动放置/idle pull 都按 CPU
  编号升序取两把 `rq_lock` 后 dequeue/enqueue；BLOCKED 任务的改绑移动 sleepq，
  并把绝对 timeout 从源 CPU tick 域重基到目标 CPU tick 域。调度器在释放
  `rq_lock` 前设置 `prev->cpu.switching_out`/`cpu->finish_task`，next 任务在
  `kt_sched_finish_switch()` 签收后才允许该 READY 任务被迁移；RUNNING 任务仍不做
  远程迁移。
- 任务可在任意两条指令之间被抢占并迁移，所以凡是读取 `this_cpu()`/`cpu->current`
  并据此选择 `rq_lock`、sleepq、时间模块 hrtimer 队列或 tick 域的路径，都必须先在本地关
  中断再取同一份 CPU/current 快照。`kt_sched_current()`、阻塞前的上下文校验、
  `kt_task_exit()`、`kt_task_block()`、tick/hrtimer 睡眠入口及唤醒清理、
  `kt_wait_queue_wait()` 的 timeout 初始基准与重基均遵循此规则；否则可能在两次
  读取之间切到另一 CPU 后用旧 CPU 的 current、队列或 deadline。定时等待的
  局部 deadline 在每次重新入 sleepq 前、持有 wq 锁时按当前 CPU 重基。
- 中断入口只做计数/EOI、处理本 CPU sleepq 的超时、按当前类 tick 结果/事件
  设置 `need_resched` 或 panic，不在 ISR 内切换；trap 返回钩子消费 `need_resched`，
  `kt_sched_schedule()` 拒绝 IRQ
  context。timer ISR 的 `kt_task_sleep_tick()` 不获取 wait queue/mutex 锁，也不调用
  调度器；其后 `kt_sched_tick()` 在本地 `rq_lock` 下调用当前任务的
  `sched.class->tick()`（fair 推进 vruntime/runtime_ticks；返回 bool 决定是否置
  need_resched；RT FIFO 不因 tick 置 need），也不调度。被唤醒的等待者自己清理
  可能残留的 `links.wait`。`rt_mutex` 使用独立的全局 PI 锁，锁顺序
  `rt_mutex_pi_lock -> rq_lock`；阻塞的 rt_mutex 等待者复用 `links.wait`，
  owner 通过 `pi.priority` 临时继承最高等待者优先级，unlock 直接转移所有权并
  唤醒新 owner。
- 锁对象不保存 IRQ flags；irqsave 的 flags 必须在调用点局部变量中。
  `kt_sched_schedule()` 拒绝 IRQ context 和 preempt_count != 0，spinlock 持锁
  期间不得睡眠/让出。SMP 锁顺序：wait-queue/mutex condition lock ->
  target `rq_lock`；`rt_mutex_pi_lock -> rq_lock`；timer 只取本 CPU `rq_lock`。
- console 的一次公共输出调用由 irqsave spinlock 串行化；ISR 不得打印，锁不可重入。
  任何使用 console 锁/`this_cpu()` 的路径之前都必须先初始化 per-CPU GS。
- 阻塞原语入口统一调用 `kt_task_assert_can_block()`：IRQ、持锁/关中断、idle、
  非 RUNNING 状态都 panic。条件检查、links.wait 入队、state=BLOCKED 和可选的
  sleepq 入队由同一个 wait-queue/mutex 锁保护，并在持该锁时通过
  `kt_task_prepare_block()` 取本地 `rq_lock`；唤醒方用同一条件锁更新条件、摘除
  links.wait 并调用 `kt_task_unblock()`，由它在目标 `rq_lock` 下完成唤醒。wait queue
  回调在锁内执行，禁止睡眠、阻塞或再取锁。
- AP 的 scheduler/idle/timer 由 `smp_set_ap_scheduler()` 在 BSP 启动 AP 前决定；
  BSP 的 LAPIC timer 标定（或 TSC-deadline 模式选择）必须发生在 AP 启动之前。
  阶段 1a/2–6、7a 单核 selftest、8a perf 以及 8 的 order/wake/mutex/rt-perf
  （CPU0-only）走 AP direct idle；normal、SMP bridge、affinity、phase7c
  balance/stress 和 8 的 rt-mutex-smp（SMP=4）selftest 走 AP scheduler。
- 每个小阶段先写清契约和验收，再实现；改 SMP 等编译配置必须用独立构建目录，
  不能复用不同配置的 `.o`。对象名保留 `.c`/`.S` 扩展，避免同名 C/汇编碰撞。
- 协作更新（2026-12-15）：用户明确让 AI 继续写实现、由用户审查；
  原计划中 switch/调度器/锁由用户先写的默认分工对阶段 2/3/4/5/6、SMP 基础、
  阶段 7a/7c、阶段 8a 及阶段 8 放宽。
  阶段日志中列出了审查问题和契约。console 锁已按 ADR 0003 在阶段 4 启用 timer
  前引入，并在阶段 5 迁移到正式 irqsave spinlock。selftest 源码当前位于 `tests/`；
  提交 `15d7288` 从 `kernel/` 移入，旧阶段日志中的 `kernel/*_selftest.c` 是
  移动前路径。
