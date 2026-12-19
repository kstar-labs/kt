# 阶段 5：抢占控制与 spinlock

- 日期：2026-12-15
- tag：`phase5-complete`
- 前提：`phase4-complete`
- 范围：per-task `preempt_count`、`spin_lock`/`spin_lock_irqsave`、
  `preempt_enable`、原子上下文检查、console 锁迁移

> 协作说明：用户明确让 AI 继续写实现、由用户审查；阶段 2/3/4/5 按此执行。
> 本阶段保持阶段 1a/2/3 的旧测试契约（IF=0 下仍允许显式调度）。

## 实现

- `include/task.h` / `kernel/task.c`
  - `struct task` 增加 per-task `uint32_t preempt_count`；
  - `task_init_boot()` 与 `task_create()` 清零；计数随任务切换保存；
- `include/preempt.h` / `kernel/preempt.c`
  - `preempt_disable()` / `preempt_enable()` / `preemptible()`；
  - 早期尚未有 current task 时 disable 不记账；
  - enable 在计数归零、IF 已开、非 IRQ context、`need_resched` 置位时，
    关本地 IF 后调用 `sched_schedule()`，返回恢复调用点 flags；
  - underflow 显式 panic；
- `include/spinlock.h` / `include/arch/x86_64/spin_lock_impl.h`
  - 只有 lock word 的 `spinlock_t`；`SPINLOCK_INIT` 与 `spinlock_init()`；
  - `spin_lock()` = preempt_disable + 原子 exchange acquire，不关 IF；
  - `spin_unlock()` = release + preempt_enable；
  - `spin_lock_irqsave()` = 调用点保存 flags、关本地 IF、spin_lock；
  - `spin_unlock_irqrestore()` = spin_unlock 后恢复调用点 flags（先放锁，再恢复
    flags；恢复后 pending timer IRQ 由 trap 返回处理）；
- `arch/x86_64/trap.c` / `kernel/sched.c`
  - `trap_return_check()` 改用 `preemptible()`；持锁时保留 `need_resched`，
    不切走持锁任务；
  - `sched_schedule()` 拒绝 IRQ context 与 `preempt_count != 0`；
- `kernel/console.c` / `include/console.h`
  - console 锁从临时 atomic test-and-set 迁移到全局 irqsave spinlock；
  - 公共输出函数包住一次完整调用，raw 输出函数避免递归；
  - 锁不可重入、ISR 不打印的限制保持不变；
- `kernel/lock_selftest.c`
  - 新增阶段 5 A/B 双任务验收；
  - 编译期断言 `spinlock_t` 只有 lock word，IRQ flags 不能放进锁对象；
- `kernel/main.c`
  - 新 token `selftest=locks`；阶段 5 验收限定 SMP=1；
  - 重要启动修复：把 `cpu_init_local(0)` 移到第一次公共 console 输出之前，
    因为 console spinlock 的 `preempt_disable()` 会调用 `this_cpu()`；
- `Makefile`
  - 新增 `kernel/preempt.c`、`kernel/lock_selftest.c`、`make test-phase5`。

## 关键不变量

- `preempt_count` 属于任务，不能在 `struct cpu`；
- 持普通 spinlock 时 timer IRQ 仍可发生（tick 继续），但 trap 返回不得切走
  持锁任务；`need_resched` 保留到 `preempt_enable()`；
- 持 irqsave spinlock 时本地 IF 关闭，tick 暂停；解锁恢复 flags 后处理 pending
  IRQ；
- `sched_schedule()` 不得在 IRQ context 或 `preempt_count != 0` 时调用；
- irqsave 的 flags 只能存调用点局部变量，锁对象无 flags 字段；
- console 锁已使用正式 irqsave spinlock；第一次 console 输出前必须有有效的
  per-CPU GS；
- 阶段 5 只在 BSP、SMP=1 上验收；跨 CPU 互斥/内存顺序留到 7b。

## 测试与结果

阶段 5：

```bash
make test-phase5
```

最终代码连续运行 5 次全部通过（开发过程中还做过一次 10 连跑）。串口日志包含：

```text
lock: hold_ticks=5 b_runs=1 irqsave_delta=0 trap_sched=1
TEST PASS: spinlock-normal
TEST PASS: spinlock-irqsave
TEST PASS: preempt-count
TEST PASS: preempt-enable-sched
TEST PASS: phase5
```

原始日志：`docs/logs/phase5-locks-smp1.log`。

验收含义：

- A 持普通 spinlock 期间等了 5 个 timer tick；`timer_ticks` 前进证明 timer IRQ
  确实发生，B 没有运行证明计时器没有切走持锁任务；
- A 解锁后 `preempt_enable()` 必须让 B 运行；B 在 irqsave 区内忙等 10 ms，
  `timer_ticks` 不变；B 解锁恢复 flags 后，pending timer IRQ 触发 trap 返回并
  最终切回 A。若 B 在取锁前被 timer 抢占，A 会在 `spin_unlock()` 返回后通过
  `sched_yield()` 等待 B 完成，再进入终检；
- 终检锁对象 lock word 为 0、A/B `preempt_count` 为 0、B 在 run queue、
  boot/idle task 为 READY 且不在队列、timer 未 masked、canary 完整。

回归：

- `make test-phase4`：PASS（2 个 timer 抢占 worker + 两条 2048 位 console 长行）；
- `make test-phase3`：PASS（协作调度、IF=0、timer masked 契约不变）；
- `make test-phase2`：PASS（手动 task_switch、入口关中断契约不变）；
- `make test-matrix`：阶段 1a SMP=1/2/4 3/3 PASS；
- 正常启动 SMP=1、SMP=4：进入 idle，无 panic；
- `make test-phase5 SMP=2` 被 Makefile 明确拒绝。

## 负向验证（测试能抓错）

1. 让 `trap_return_check()` 忽略 `preempt_count`（只检查 `irq_depth`）：
   `PANIC: sched_schedule: task 1 has preempt_count=1`，harness FAIL；
2. 把 `preempt_disable()` / `preempt_enable()` 改成 no-op（去掉抢占计数）：
   `PANIC: lock test: preemptible inside normal spinlock`，harness FAIL；
3. 让 `spin_lock_irqsave()` 关中断后又立刻开中断（不屏蔽本地 IF）：
   `PANIC: lock test: irqsave spinlock left IF enabled`，harness FAIL；
4. 让 `preempt_enable()` 不消费 `need_resched`（计数归零后直接返回）：
   `PANIC: lock test: preempt_enable did not schedule after unlock`，harness FAIL；
5. 临时在 A 持有普通 spinlock 时直接调用 `sched_schedule()`：
   `PANIC: sched_schedule: task 1 has preempt_count=1`，harness FAIL。

最初只删除 `spin_lock()` 中的 `preempt_disable()` 时，因为
`spin_unlock()` 仍会 `preempt_enable()`，测试确实失败，但 panic 路径中的
不匹配计数又引发了后续异常风暴；因此另做了第 2 项的干净 no-op 注入来验证
测试对抢占保护的依赖。

## 失败 / 修正记录

- **首次集成后完全无串口输出，QEMU 以 0 退出。** 根因是 console 改用正式
  spinlock 后，`preempt_disable()` 会通过 `this_cpu()` 读取 current；但启动
  代码原本在 `cpu_init_local(0)`（设置 GS base）之前就先 `console_write()`。
  GS 仍为 0 时，地址 0 附近的低内存被当成 `struct cpu`/current 指针，首次输出
  即触发早期异常。把 `cpu_init_local(0)` 移到第一次公共 console 输出之前后，
  所有测试恢复正常；`console_init()` 仍可在 per-CPU 初始化前执行。
  `include/console.h` 和 `include/cpu.h` 已写明这个启动不变量。
- 没有发现正常路径的运行时失败；首次修复启动顺序后，`make test-phase5`
  和阶段 1a-4 回归均通过。

## 请重点审查

1. `preempt_count` 的归属和生命周期：boot/idle、新建任务、切换后都保持正确；
2. `trap_return_check()` 在持锁时保留 `need_resched` 的处理，以及
   `preempt_enable()` 在计数归零时消费它的时机；
3. irqsave 解锁顺序：先放锁并 `preempt_enable()`（此时 IF 仍关），再恢复
   调用点 flags，让 pending timer IRQ 在 trap 返回路径处理；
4. `preemptible()` 只检查 `irq_depth == 0` 与 `preempt_count == 0`，不把
   “IF=0”本身当作不可调度判据（阶段 3 的 IF=0 测试和 trap 返回调度依赖这点）；
5. console 锁迁移到统一模型后，早期启动 GS 初始化顺序的新约束；
6. 本阶段暂未引入 `preempt_schedule_depth`，跨 CPU 互斥/run queue 锁和
   跨 CPU 压力测试按计划留到 7b。
