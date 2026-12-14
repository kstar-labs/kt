# ADR 0006: 阶段 4 时钟中断、trap 返回抢占与 console 串行化

- 日期：2026-12-15
- 状态：接受
- 范围：阶段 4（LAPIC timer、trap 返回调度、need_resched/irq_depth、console 锁）

## 背景

阶段 1a 已经有 256 项 IDT、完整 trap frame 和 IDT 中断入口；阶段 3 有
per-CPU run queue/current/idle 和协作式 FIFO 调度。阶段 4 要引入 timer
抢占，同时按 ADR 0003 先完成 console 串行化。计划本阶段仍限定 SMP=1，
不做 preempt_count、正式 spinlock、等待队列、mutex 或 task exit。

trap 处理有一个关键约束：不能在 timer ISR 里直接调用调度器。ISR 只记录
“需要重新调度”，真正的上下文切换必须发生在 trap 返回路径；trap frame
必须保留在被切走任务的栈上，恢复后还能 IRETQ 回到被中断现场。

## 决策

1. **Timer 与 tick：**
   启用 LAPIC timer，periodic 模式、向量 `0x20`、目标 1 kHz。启动前用
   PIT 忙等 10 ms 标定 LAPIC 当前计数（div=16），再写入周期初值。
   timer ISR 只做：`timer_ticks++`、atomic 置本 CPU `need_resched=1`、
   发 EOI；它不调用 `sched_schedule()`。
   为保持旧阶段测试含义，timer 只在阶段 4 selftest 和正常启动的 BSP 路径
   启动；阶段 1a/2/3 selftest 路径仍保持 LVT timer masked。
2. **irq_depth / in_irq_context：**
   `trap_dispatch()` 是薄包装：进入时 `irq_depth++`，调用实际 handler，
   返回时 `irq_depth--`。`in_irq_context()` 为 true 时禁止调度。
   该深度按 trap 上下文计，包括异常 handler。
3. **Trap 返回路径调度：**
   `exception.S` 在 `trap_dispatch()` 返回后、恢复 GPR/IRETQ 之前调用
   `trap_return_check()`。该函数检查 `irq_depth==0` 和 `need_resched`，
   在返回路径调用 `sched_schedule()`，并增加 `trap_sched_count`。
   scheduler 在进入时清 `need_resched`；trap frame 留在当前任务栈上，
   切换后由被恢复任务继续返回路径，最后 IRETQ 恢复 RFLAGS/IF。
   timer handler 永不调用 scheduler。
4. **调度器中断状态：**
   `sched_schedule()` 自己 `arch_irq_save()`、关中断做决策/切换，返回时
   `arch_irq_restore()`；要求不在 IRQ context。这样任务可以在 IF=1 下
   `sched_yield()`，trap 返回路径可以在 IF=0 下调度。`sched_init()` 和
   `sched_enqueue()` 仍要求 IF=0。
   新任务在 `task_bootstrap()` 中显式开中断；阶段 2/3 的 selftest 任务入口
   显式关中断，保持旧的 IF=0 手动切换/协作调度契约。阶段 4 以及之后的
   普通任务默认以 IF=1 进入。
5. **Console 串行化（落实 ADR 0003）：**
   公共 `console_putc/write/printf/vprintf` 在 `arch_irq_save()` 后获取一个
   全局 atomic test-and-set spinlock，并在一次完整输出（格式化和所有串口
   写入）结束后释放锁、恢复调用点 flags。内部使用 raw 输出函数，避免公共
   函数互相递归。timer/IPI ISR 不打印；该锁不可重入。它满足阶段 4 “任务打印
   期间不能被 timer 抢占”的门禁，但还不是正式 spinlock/preempt_count 语义。
6. **验收实现：**
   `selftest=preempt` 创建两个从不 yield 的 worker；timer 每 1 kHz tick，
   trap 返回路径在两者间切换。两 worker 各自在达到 tick 阈值后
   输出一条 2048 位数字的 `CONSOLE-A/B` 长行；harness 用 `--expect-regex`
   要求整行在串口日志中连续出现。完成者校验 timer tick、trap 返回调度计数、
   run queue/idle 状态和 canary 后退出。
   负向验证：
   - 去掉 timer handler 的 `need_resched` 设置 → 测试超时；
   - 绕过 console_write 的锁 → 两个长行 regex 断裂，harness 判 FAIL；
   - 在 timer handler 里调用 `sched_schedule()` → scheduler 在
     `in_irq_context()` 处 panic。
   `make test-phase4` 显式拒绝 SMP!=1。

## 后果

- 阶段 5 需要实现 per-task/preempt_count 和正式 spinlock 语义，并把
  console 锁纳入统一模型；当前 console 锁是阶段 4 的最小 IRQ-masking
  spinlock，不可重入，ISR 仍禁止打印。
- timer 和 scheduler 只在 BSP 上初始化；AP 仍没有 timer、task idle、
  need_resched IPI 或迁移。
- 没有 tickless、tick 统计接口、sleep/wait、task exit；idle 在 BSP 正常
  路径上被 timer tick 唤醒并由返回路径调度，但没有睡眠队列。
- timer 通过 PIT 标定，tick 周期存在标定误差；验收使用计数（ticks/trap
  sched count）而不是精确墙钟。
- 新任务以 IF=1 启动，但阶段 2/3 selftest 任务显式关中断，阶段边界语义
  由测试入口维护。`task_switch()` 的手动 IF=0 契约仍保留。
- 异常/panic 在 console 锁被同一 CPU 持有时没有重入保护；阶段 4 不声称
  ISR/panic 可重入打印，后续锁语义需要处理这个边界。

阶段 5 已按上述边界实现正式 spinlock/preempt_count 语义并把 console 锁
迁移到 irqsave spinlock；实现记录见 ADR 0007。

阶段 6 在 timer tick 上追加了 sleep/wait 超时扫描（仍绝不调用调度器），
实现记录见 ADR 0008。
