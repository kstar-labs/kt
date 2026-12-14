# ADR 0007: 阶段 5 抢占控制与 spinlock

- 日期：2026-12-15
- 状态：接受
- 范围：阶段 5（per-task preempt_count、spinlock API、preempt_enable、原子上下文检查、console 锁迁移）

## 背景

阶段 4 的 LAPIC timer 在 trap 返回路径根据 `need_resched` 抢占任务，但还没有
抢占计数和正式 spinlock：内核无法区分“可以被动抢占”和“正在持锁/原子区”，
console 也只有一个临时的 IRQ-masking test-and-set 锁。阶段 5 的目标是把
“原子锁”和抢占控制连成完整语义，同时保持阶段 1a/2/3 的旧测试契约。

## 决策

1. **Per-task preempt_count：**
   `struct task` 增加 `preempt_count`，在 `task_create()` / `task_init_boot()`
   清零。`preempt_disable()` 递增当前任务计数，`preempt_enable()` 递减并检查
   是否应消费 `need_resched`；`preemptible()` 要求 `irq_depth == 0` 且当前任务
   计数为 0。
   计数必须随任务保存，不能放在 `struct cpu`。早期启动尚无 current task 时
   `preempt_disable()` 不记账；此时尚未启用 timer，正式调度开始前 current 会被
   设置为 idle task。

2. **spinlock 对象与内存序：**
   `include/spinlock.h` 定义只有 lock word 的 `spinlock_t`，IRQ flags 绝不存入
   锁对象。x86_64 实现在
   `include/arch/x86_64/spin_lock_impl.h`：
   - `spin_lock()`：先 `preempt_disable()`，再用原子 exchange acquire 锁；
     不改变 IF；
   - `spin_unlock()`：release 锁，再 `preempt_enable()`；
   - `spin_lock_irqsave()`：先用 `arch_irq_save()` 保存调用点 flags 并关本地
     IF，再走 `spin_lock()`（因此同时增加 preempt_count）；
   - `spin_unlock_irqrestore()`：先 `spin_unlock()`，再恢复调用点 flags。
     恢复 flags 时 IF 仍为 0，所以此处的 `preempt_enable()` 不会直接调度；
     pending timer IRQ 在 flags 恢复后才可交付，由 trap 返回路径检查并调度。
   测试用编译期断言要求 `spinlock_t` 只包含 lock word。

3. **抢占点与原子上下文检查：**
   - timer ISR 仍然只 `timer_ticks++`、置 `need_resched`、EOI，不调用调度器；
   - `trap_return_check()` 通过 `preemptible()` 判断：如果当前任务持有
     spinlock（`preempt_count != 0`），它不消费 `need_resched`，计数保持 pending；
   - `sched_schedule()` 拒绝 IRQ context 和 `preempt_count != 0` 的调用；
   - `preempt_enable()` 在计数归零、IF 已开、且存在 `need_resched` 时，先
     `arch_irq_save()` 关本地中断，再调用 `sched_schedule()`，返回后恢复调用点
     flags。这样不会在检查与切换之间被 timer 中断抢占；
   - IF=0 本身不单独作为“不可调度”的判据：trap 返回和 `sched_schedule()` 的
     内部入口本来就使用 IF=0，调度器自己保存/恢复 flags。原子性由
     `preempt_count`（持锁）和 `irq_depth`（IRQ 上下文）表达；显式持 irqsave
     锁的路径同时有这两层保护。
   本阶段没有引入 `preempt_schedule_depth`；当前 trap 返回与 `preempt_enable()`
   都在进入 `sched_schedule()` 前以 IF=0 运行，单核路径不存在调度重入。后续如果
   SMP 或新的调度入口出现可被抢占的调度窗口，再按 per-task 语义补齐该深度。

4. **console 锁迁移：**
   阶段 4 的临时 atomic spinlock 替换为全局 `spinlock_t`；
   `console_putc/write/printf/vprintf` 用
   `spin_lock_irqsave()` / `spin_unlock_irqrestore()` 包住一次完整输出，
   raw 输出函数继续避免递归。锁仍然不可重入，ISR 不打印。
   期间发现一个启动顺序约束：console 锁的 `preempt_disable()` 会通过
   `this_cpu()` 读取当前任务，因此必须在第一次公共 console 输出前完成
   `cpu_init_local(0)`（设置 GS base）。否则 GS=0 时访问地址 0 的低内存会被
   当成 `struct cpu`，首次输出即在早期启动路径触发异常。`console_init()`
   （只初始化串口）仍在 per-CPU 初始化之前；现在首个 `console_write()` 在
   `cpu_init_local(0)` 之后。

5. **验收实现：**
   `selftest=locks` 创建两个任务 A/B：
   - A 持普通 spinlock 等待 5 个 timer tick，验证 tick 前进、B 未运行、
     `preemptible()` 为 false；A 解锁后 `preempt_enable()` 必须调度 B；
   - B 持 irqsave spinlock 忙等 10 ms，验证 `timer_ticks` 不变；解锁后
     pending timer IRQ 必须通过 trap 返回切回 A。若 B 在取锁前就被 timer
     抢占，A 会在 `spin_unlock` 返回后用 `sched_yield()` 等待 B 完成；
   - 终检锁已释放、A/B `preempt_count` 为 0、B 已入 runq、idle 状态、timer
     未 masked、canary 和 trap 返回调度计数；
   - 标记：`TEST PASS: spinlock-normal`、`spinlock-irqsave`、`preempt-count`、
     `preempt-enable-sched`、`phase5`。
   负向验证：
   - 让 trap 返回忽略 `preempt_count` → scheduler 在
     `preempt_count=1` 处 panic；
   - 让 `preempt_enable()` 不消费 `need_resched` → A 落锁后报
     `preempt_enable did not schedule after unlock`；
   - 让 `spin_lock_irqsave()` 不屏蔽本地 IF → B 报
     `irqsave spinlock left IF enabled`；
   - 在持锁时直接调用 `sched_schedule()` → scheduler atomic-context panic；
   - 去掉抢占计数/`preempt_disable` → 测试失败。
   `make test-phase5` 显式拒绝 SMP!=1。

## 后果

- 持普通 spinlock 时 timer IRQ 仍发生并累加 tick，但 trap 返回不会切走持锁
  任务；释放锁时可成为调度点。持 irqsave spinlock 时本地 tick 暂停，解锁恢复
  flags 后 pending tick 被处理。
- flags 只在调用点局部变量中保存；锁对象没有 flags 字段。spinlock 目前没有
  `spin_trylock`、公平性/票据、锁顺序检查或优先级继承。
- 跨 CPU 的真正互斥、内存顺序压力和 run queue 锁属于 7b；本阶段只验证单核
  抢占/中断语义。scheduler/timer 仍只在 BSP 上初始化。
- console 锁现在走统一 spinlock/preempt 语义，但仍不可重入；panic/异常在持锁
  期间打印的边界留待后续阶段，异步 log/ring buffer 也未实现。
- 首次 console 输出前必须先建立 per-CPU GS；这是新的启动不变量。
- 未实现 block/exit/wait queue/mutex；任务仍不能睡眠，持锁任务不能合法让出。
