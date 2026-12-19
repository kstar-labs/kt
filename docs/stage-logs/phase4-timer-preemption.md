# 阶段 4：时钟中断、trap 返回抢占与 console 串行化

- 日期：2026-12-15
- tag：`phase4-complete`
- 前提：`list-port`（`list_t` run queue）已完成
- 范围：LAPIC timer、IDT 中断入口、irq_depth/need_resched、trap 返回调度、
  console 锁

> 协作说明：用户明确让 AI 继续写实现、由用户审查；阶段 2/3/4 按此执行。
> 本阶段落实 ADR 0003 的 console 门禁。

## 实现

- `arch/x86_64/lapic.c` / `include/lapic.h` / `kernel/timer.c` / `include/timer.h`
  - `lapic_timer_start(vector, hz)`：div=16，先 mask，PIT 忙等 10 ms 标定
    LAPIC 计数器，然后 periodic 模式、向量 0x20、1 kHz；
  - `timer_start()`：要求 scheduler 已初始化且 IF=0，调用 LAPIC timer；
  - `TIMER_TICK_HZ = 1000`；
- `arch/x86_64/trap.c` / `include/trap.h`
  - `TRAP_VECTOR_TIMER = 0x20`；
  - timer handler 只做 `timer_ticks++`、atomic `need_resched=1`、EOI；
  - `trap_dispatch()` 用 per-CPU `irq_depth` 包裹实际 handler；
  - `in_irq_context()` 供 scheduler 检查；
  - `trap_return_check()`：depth==0 且 need_resched 时调用
    `sched_schedule()`，并增加 `trap_sched_count`；
- `arch/x86_64/exception.S`
  - 在 `trap_dispatch()` 返回后、恢复 GPR/IRETQ 前调用
    `trap_return_check()`；trap frame 留在被切走任务的栈上；
- `include/cpu.h`
  - 增加 `irq_depth`、`need_resched`、`timer_ticks`、`trap_sched_count`；
- `include/arch/x86_64/cpu.h`
  - 增加 `arch_irq_enable()`、`arch_irq_save()`、`arch_irq_restore()`；
- `kernel/sched.c` / `include/sched.h`
  - `sched_schedule()` 自己保存 flags、关中断、清 `need_resched`，拒绝
    IRQ context 调用，切换返回后恢复 flags；
  - 任务可以在 IF=1 下 yield；trap 返回路径在 IF=0 下调度；
  - `sched_init()`/`sched_enqueue()` 仍要求 IF=0；
- `kernel/task.c`
  - 新任务在 `task_bootstrap()` 中显式开中断；
  - 阶段 2/3 selftest 任务入口显式关中断，保持各自阶段的 IF=0 契约；
- `kernel/console.c` / `include/console.h`
  - 公共输出函数在本地关中断后获取全局 atomic spinlock，包住一次完整输出；
  - 内部 raw 输出函数避免递归锁；
  - `console.h` 明确锁不可重入、ISR 不得打印；
- `kernel/main.c`
  - 新 token `selftest=preempt`；正常 BSP 路径在 `sched_init()` 后调用
    `timer_start()`；
  - 阶段 1a/2/3 selftest 路径不启动 timer；
  - 阶段 4 验收限定 SMP=1；
- `kernel/preempt_selftest.c`
  - 两个 worker 从不调用 `sched_yield()`，验证被 timer 抢占；
  - 每个 worker 达到 tick 阈值后输出一条 2048 位数字的 `CONSOLE-A/B` 长行；
  - 最后完成的 worker 校验 timer tick、trap-return 调度计数、run queue/idle
    状态、canary，然后关闭本地中断并打印 PASS/退出；
- `tests/qemu_harness.py`
  - 增加 `--expect-regex`（对 CRLF 归一化后的日志做多行 regex 检查）；
- `Makefile`
  - 新增 `kernel/timer.c`、`kernel/preempt_selftest.c`、`make test-phase4`。

## 关键不变量

- timer IRQ 只 tick/EOI/need_resched；它永远不调用 `sched_schedule()`；
- 调度只发生在 trap 返回路径（`trap_return_check()`）或显式 yield；
- `sched_schedule()` 不得在 IRQ context 调用；进入时清 need_resched；
- trap frame 在上下文切换时保留，恢复后继续返回路径并 IRETQ；
- console 的一个公共输出调用在本地关中断下串行化；ISR 不打印，锁不可重入；
- 阶段 1a/2/3 测试路径 timer 仍 masked；阶段 4 测试/正常 BSP 路径 timer
  启用；
- AP 仍没有 scheduler/timer；阶段 4 不声称 SMP 抢占。

## 测试与结果

阶段 4：

```bash
make test-phase4
```

结果：PASS；最终代码连续运行 5 次全部通过。串口日志包含两条完整的
`CONSOLE-A-...`/`CONSOLE-B-...` 长行和：

```text
preempt: timer started
preempt: ticks=13 loops=.../... trap_sched=13
TEST PASS: timer-irq
TEST PASS: preempt-no-yield
TEST PASS: trap-return-sched
TEST PASS: console-lock
TEST PASS: phase4
```

原始日志：`docs/logs/phase4-preempt-smp1.log`（长行较长，按原始串口快照保留）。

回归：

- `make test-phase3`：PASS（list、no-timer、协作轮转仍成立）；
- `make test-phase2`：PASS（任务入口关中断，手动 task_switch 契约不变）；
- `make test-matrix`：阶段 1a SMP=1/2/4 3/3 PASS；
- 正常启动 SMP=1、SMP=4：BSP 启动 scheduler+timer 后进入 idle，AP 仍
  direct idle；3 秒内无 panic；
- `make test-phase4 SMP=2` 被 Makefile 明确拒绝。

负向验证（测试本身能抓错）：

1. 临时去掉 timer handler 的 `need_resched=1`：测试 10 秒超时，只有
   `CONSOLE-A` 完成、`CONSOLE-B` 未出现；
2. 临时让 `console_write()` 绕过锁：两个 2048 位长行的 regex 均失败，
   harness 判 FAIL；
3. 临时在 timer handler 中调用 `sched_schedule()`：
   `PANIC: sched_schedule: called from IRQ context`，harness 判 FAIL。

## 失败 / 修正记录

- Makefile 的 `--expect-regex '^...$'` 中 `$` 被 GNU make 当作变量展开，
  导致 regex 参数丢失、harness 报 missing regex。改为 `$$` 后通过。
- console 锁测试最初用 87 字符长行；在 QEMU 串口写速度下，即使绕过锁，
  一次写也可能在 timer tick 前完成，测试误 PASS。改用 2048 位数字长行后，
  绕过锁的 fault injection 能稳定触发 regex 失败，测试才有判别力。
- 没有其他运行时失败；timer calibration、IRQ 进入和 trap 返回切换在首次
  集成测试后通过。

## 风险 / 待观察

- console 锁不可重入；如果同一 CPU 在持锁打印时发生同步异常/panic 并再次
  打印，可能自锁。阶段 4 仅保证 timer/IPI ISR 不打印；阶段 5 统一锁语义时
  需要处理该边界。
- console 锁用本地关中断防止抢占，打印长行期间 tick 会停；这是本阶段最小
  实现的取舍。
- timer 只在 BSP 启动；AP 没有 per-CPU timer、idle task 或 need_resched IPI。
- 没有 preempt_count/spinlock、等待队列、mutex、sleep/wake、task exit。
- `sched_schedule()` 仍要求 current RUNNING 并会重新入队；block/exit 需要
  后续状态和非入队路径。
- 新任务默认 IF=1，但阶段 2/3 selftest 任务入口关中断；这是阶段测试边界，
  不是普通任务的默认行为。
- timer tick 由 PIT 标定，存在误差；测试用 tick/trap 计数而不是精确墙钟。

## 供审查的问题

1. 为什么 timer ISR 只能设置 `need_resched`，不能在 handler 内切换？
   trap frame 如何在切换后恢复？
2. `irq_depth` 为什么要在 `trap_dispatch()` 内增加/减少，而不是在 timer
   handler 内？`trap_return_check()` 看到 depth 是多少？
3. 为什么 `sched_schedule()` 要自己保存/恢复 flags？任务 yield（IF=1）与
   trap 返回调度（IF=0）的 flags 路径分别是什么？
4. console 锁为什么同时需要关中断和全局 spinlock？如果只保留其中一个，
   在当前单核 timer 场景和未来 SMP 场景分别会怎样？
5. 为什么阶段 2/3 selftest 任务要在入口关中断？如果去掉会破坏哪些旧契约？
6. 阶段 5 的 preempt_count/spinlock 应如何接管 console 锁和 trap 返回路径？
   哪些行为不能在 ISR/持锁时发生？

下一步是阶段 5：per-task preempt_count、正式 spinlock 语义、irqsave、
preempt_enable 消费 need_resched，以及 atomic context 检查。
