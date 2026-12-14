# ADR 0008: 阶段 6 阻塞、等待队列、tick 超时与 mutex

- 日期：2026-12-15
- 状态：接受
- 范围：阶段 6（BLOCKED、wait queue、task_block/task_unblock、tick 超时、非递归 mutex）

## 背景

阶段 5 已有 per-task `preempt_count` 和正式 spinlock，但任务只能运行、让出或被
抢占，不能主动睡眠；timer 只累计 tick/设置 `need_resched`。阶段 6 要加入真正的
阻塞/唤醒、基于 tick 的超时和睡眠 mutex。硬约束是：不能在持锁/IRQ/原子上下文
睡眠；条件检查和挂入等待队列必须在同一锁域内，不能丢唤醒；timer ISR 仍然绝不
调用 `sched_schedule()`。

## 决策

1. **BLOCKED 状态与 per-task 状态：**
   `TASK_STATE_BLOCKED` 表示任务不在 CPU 上、也不在 run queue 上。`struct task`
   增加 `wait_node`、`wait_queue`、`wait_timed`、`wait_deadline`、`on_cpu`、
   `wake_pending`。`wait_node` 同时用于 wait queue 和 mutex 等待表；一个任务
   同一时刻只属于一个等待队列。任务的 `on_cpu` 在成为 current 时置 true，切出
   时清 false；计时器/中断可以在任务还 `on_cpu` 时唤醒它，此时只置
   `wake_pending`，不得提前把同一任务挂入 run queue。

2. **task_block / task_unblock：**
   上层原语必须在自己的锁下完成“检查条件 + 插入 wait_node + state=BLOCKED”，
   释放锁后才调用 `task_block()`；`task_block()` 只做最后的调度步骤。若唤醒或
   计时器 trap-return 已抢先发生（state 已 RUNNING、或 BLOCKED+wake_pending），
   `task_block()` 直接返回/取消睡眠，由调用者重新检查条件。
   `task_unblock()` 是低层唤醒：调用者必须先摘除 wait_node 并更新受保护条件；
   它只把任务变成 READY/入队（或置 wake_pending），可以在任务或 IRQ 上下文
   调用，绝不调度。
   `sched_schedule()` 接受 RUNNING 或 BLOCKED current；BLOCKED current 若带
   `wake_pending` 会在切出时先变 READY 入队，否则保持睡眠。`sched_enqueue()`
   拒绝 `on_cpu` 任务。

3. **wait queue 与条件锁：**
   `include/waitqueue.h` 定义自带 spinlock + waiter 链表的 `wait_queue_t`。
   `wait_queue_wait(wq, cond, arg, timeout_ticks)` 在同一把 wq->lock 下调用
   `cond`、插入自身、设置 BLOCKED；释放锁后调用 `task_block()`，醒来后重新
   检查条件。`timeout_ticks == 0` 表示无超时；非 0 时使用绝对 tick deadline。
   条件/更新回调在 wq->lock 内执行，必须短小且不能睡眠、阻塞或再取其他锁。
   `wait_queue_signal_one/all(wq, update, arg)` 在同一锁域内更新条件并唤醒；
   `wait_queue_update()` 与 `wait_queue_wake_one/all()` 保留给显式拆步的调用者。
   因为检查+入队在锁内、信号也在同一锁下更新条件，信号无法落在“检查后、入队前”；
   因为 `wake_pending` 处理了释放锁后到真正切出的窗口，唤醒不会因任务尚未切出
   而丢失或重复入队。

4. **基于 tick 的超时：**
   每个带超时的等待使用 `wait_timed=true` + 绝对 `wait_deadline`。timer tick
   在 `timer_ticks++` 后调用 `task_sleep_tick()`，扫描静态任务池；到期的任务
   先从它所属的 wait queue 摘除（若非空）、清除超时状态，再 `task_unblock()`。
   这可以发生在任务仍 on_cpu 的阻塞准备窗口，`wake_pending` 路径负责收口。
   `task_sleep_ticks(ticks)` 提供没有 wait_node 的纯 tick 睡眠；0 立即返回。
   tick 比较使用 wrap-safe 的 `timer_tick_reached()`；显式 `wait_timed` 避免
   deadline 恰好为 0 时被误判为“无超时”。
   timer ISR 仍然绝不调用调度器，只做 tick、超时扫描、need_resched 和 EOI。

5. **非递归 mutex：**
   `mutex_t` 由一个内部 spinlock、owner 指针和 FIFO waiter 链表组成。无锁时
   直接取得 owner；被占用时，条件检查/入队/BLOCKED 在同一锁下完成，然后调用
   `task_block()`。解锁要求当前任务即 owner，清 owner 并在同一锁下唤醒一个
   waiter；没有 handoff、乐观自旋、超时、PI 或递归。同一任务递归加锁和
   非 owner 解锁显式 panic。

6. **上下文检查和验收：**
   `task_assert_can_block()` 拒绝无 current、IRQ、idle、`preempt_count != 0`、
   非 RUNNING 和 IF=0；wait/mutex/sleep 入口都调用它。
   `selftest=block` 覆盖：wait-queue 超时、纯 tick 睡眠、显式 wake-before-block
   两种路径（task_block 取消和调度器 wake_pending）、128 轮交替生产/消费、
   两个任务在 mutex 内做 read-yield-write 计数。负向注入验证见阶段日志。
   `make test-phase6` 显式拒绝 SMP!=1。

## 后果

- 单核阻塞/唤醒语义成立；跨 CPU 唤醒、IPI resched、`rq_lock` 和真正的
  SMP mutex 互斥仍属于 7b。一个任务只有一个 wait_node；mutex 没有超时/递归/PI。
- timer ISR 现在会扫描全部静态任务槽并可能取 wait-queue 锁，增加固定少量
  tick 延迟，但仍不做上下文切换；没有 sleep list/timer wheel。
- wait queue 回调在锁内执行，不能睡眠/再取其他锁；wait queue 锁在任务/ISR
  路径都必须使用 irqsave 变体，否则同 CPU 的 tick 超时路径可能自锁。
- 当所有任务都阻塞时，idle task 必须已进入 idle loop；selftest 的初始
  `sched_schedule()` 必须像正常启动一样落到 `cpu_idle_loop()`，不能把
  “回到 idle”当作测试失败。
- task exit/join 仍未实现；被阻塞的测试任务只能 park 等待测试结束。
- selftest 源码现在位于 `tests/`（提交 `15d7288` 移入）；Makefile 在
  `21b5371` 跟进。历史阶段日志中的 `kernel/*_selftest.c` 是移动前路径。


## 后续修订（SMP 基础，ADR 0009）

- 此 ADR 描述阶段 6 的单核实现；SMP 基础将全局任务池超时扫描改为每 CPU
  `sleepq`，timer tick 只取本 CPU `rq_lock`，不再获取 wait-queue 锁。超时唤醒
  的任务在重新运行后由等待者自己摘除残留 `wait_node`。
- `task_block()` 不再自己处理 `wake_pending` 的取消分支；wake-before-block
  统一由调度器在 `rq_lock` 下重新入队。
- wait queue/mutex 的阻塞准备通过 `task_prepare_block()` 在条件锁下取本地
  `rq_lock`；唤醒方在条件锁下摘除 wait_node 后调用 `task_unblock()`，由它
  在目标 CPU 的 `rq_lock` 下完成唤醒并必要时发送 reschedule IPI。
- 跨 CPU 唤醒、`rq_lock` 和真实 SMP mutex 已在 `smp-bridge` 中实现，见
  `docs/adr/0009-smp-scheduler.md`。
