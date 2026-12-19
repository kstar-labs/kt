# 阶段 6：阻塞、等待队列、tick 超时与 mutex

- 日期：2026-12-15
- tag：`phase6-complete`
- 前提：`phase5-complete`；`tests/` 目录搬迁见提交 `15d7288`，Makefile 跟进见
  提交 `21b5371`
- 范围：BLOCKED 状态、`task_block`/`task_unblock`、wait queue、tick 超时、
  非递归 mutex

> 协作说明：用户明确让 AI 继续写实现、由用户审查；阶段 2/3/4/5/6 按此执行。

## 实现

- `include/task.h` / `kernel/task.c`
  - 增加 `TASK_STATE_BLOCKED`；
  - `struct task` 增加 `wait_node`、`wait_queue`、`wait_timed`/`wait_deadline`、
    `on_cpu`、`wake_pending`；
  - `task_assert_can_block()` 拒绝 IRQ、idle、持锁（preempt_count != 0）、
    非 RUNNING、关中断和无 current task；
  - `task_block()` 只做“已准备好 BLOCKED 后的实际调度”；如果唤醒/trap-return
    已经抢先发生，则取消睡眠并返回；
  - `task_unblock()` 只把 BLOCKED 任务变 READY/入队，或在目标仍 on_cpu 时置
    wake_pending；可以在 IRQ 上下文调用，不调度；
  - `task_sleep_ticks()` 提供无 wait queue 的纯 tick 睡眠；
  - `task_sleep_tick()` 由 timer tick 调用，扫描任务池并使到期等待者超时；
- `kernel/sched.c` / `include/sched.h`
  - `sched_schedule()` 接受 RUNNING 或 BLOCKED current；
  - BLOCKED current 在仍有 `wake_pending` 时先 READY 入队，不丢失唤醒；
  - `sched_enqueue()` 拒绝 `on_cpu` 任务，`on_cpu` 随切换维护；
  - idle current 不进行普通 requeue；所有任务阻塞后正常回到 idle loop；
- `include/waitqueue.h` / `kernel/waitqueue.c`
  - `wait_queue_t` 自带 spinlock 和 waiter 链表；
  - `wait_queue_wait()` 在同一把队列锁下检查条件、插入 wait_node、设置
    BLOCKED/wait_queue/deadline；释放锁后 `task_block()`；
  - 条件回调在锁内调用，返回 true 即完成；
  - `wait_queue_signal_one/all()` 在同一个锁域内更新条件并唤醒；
  - `wait_queue_update()`/`wait_queue_wake_one/all()` 保留显式拆步接口；
  - `wait_queue_detach_waiter()` 供 tick 超时路径摘除 waiter；
- `include/timer.h` / `arch/x86_64/trap.c`
  - `timer_tick_reached()` 提供 wrap-safe 绝对 tick 比较；
  - timer handler 在 `timer_ticks++` 后调用 `task_sleep_tick()`，仍不调用调度器；
  - `wait_timed` 显式表达超时，避免绝对 deadline 恰好为 0 时误判；
- `include/mutex.h` / `kernel/mutex.c`
  - 一个内部 spinlock + owner + FIFO waiter 链表；
  - 非递归、非 PI、无乐观自旋/超时；
  - 条件检查、入队、BLOCKED 在同一锁下；解锁清 owner 并在同一锁下唤醒一个；
  - 同一任务递归加锁、非 owner 解锁 panic；
- `tests/wait_selftest.c`
  - wait timeout、纯 sleep timeout；
  - 确定性的 wake-before-block 两种路径（task_block 取消和调度器 wake_pending）；
  - 128 轮交替生产/消费；
  - 两个任务在 mutex 内做 read-yield-write 计数；
  - 检查 wait queue、mutex owner/waiters、超时字段、canary 和完成条件；
- `kernel/main.c` / `Makefile`
  - token `selftest=block`；
  - `make test-phase6`，显式拒绝 SMP!=1；
  - selftest 源文件在 `tests/`。

## 关键不变量

- 条件检查 + wait_node 入队 + state=BLOCKED 必须在同一把 wait-queue/mutex 锁下；
- 阻塞任务不在 run queue 上；`on_cpu` 任务不会被 `sched_enqueue()` 重复入队；
- 任务在真正切出前被唤醒时只能置 `wake_pending`，由 `task_block()` 或
  `sched_schedule()` 统一收口；
- timer tick 可以醒来等待者，但 timer ISR 绝不调用 `sched_schedule()`；
- 阻塞原语不得在 IRQ、持锁、关中断、idle 或非 RUNNING 上下文调用；
- mutex 非递归、非 PI；一个任务只有一个 wait_node，同一时刻只能等一个对象；
- 阶段 6 只在单核验收；跨 CPU 唤醒/互斥留到 7b。

## 测试与结果

阶段 6：

```bash
make test-phase6
```

（最终重复结果见本节末尾的“最终验证”。）

串口验收内容包括：

```text
block: waits=128 consumed=128 mutex=128 mutex_done=2 ticks=16 trap_sched=16
TEST PASS: wait-queue
TEST PASS: wait-timeout
TEST PASS: sleep-tick
TEST PASS: wake-before-block
TEST PASS: lost-wakeup
TEST PASS: mutex
TEST PASS: phase6
```

原始日志：`docs/logs/phase6-block-smp1.log`。

- `wait-timeout`/`sleep-tick` 用 `timer_ticks` 验证超时至少经过 8 个 tick；
- wait 队列生产/消费每轮由 `wait_queue_signal_all()` + `sched_yield()` 交替；
- mutex worker 在持有锁期间主动 yield，并在锁外再次 yield，强制发生阻塞与
  竞争；read-yield-write 让无锁实现必然丢计数；
- 终检 mutex owner==NULL、waiters 空、lock word==0，超时字段无泄漏，
  所有测试任务 canary 完整。

## 负向验证（测试能抓错）

1. **持 spinlock 睡眠**：在 wait 测试中持 `test_mutex.lock` 调用
   `task_sleep_ticks(1)` → `PANIC: task_sleep_ticks: task 2 has preempt_count=1`；
2. **在 IRQ 中睡眠**：在 timer handler 中调用 `task_sleep_ticks(1)` →
   `PANIC: task_sleep_ticks: called from IRQ context`；
3. **去掉 tick 超时扫描**：删除 timer handler 的 `task_sleep_tick()` → 测试
   10 秒超时，无完成标记；
4. **破坏 wake-before-block**：同时删除 `task_block()` 的 wake_pending 取消和
   `sched_schedule()` 的 wake_pending 处理 → 测试 10 秒超时；
5. **去掉 mutex 语义**：把 mutex_lock/mutex_unlock 变 no-op → 计数为 64、
   期望 128，`PANIC: phase6: mutex counter=64, expected 128`；
6. **强制 check→enqueue 竞态**：在 `wait_queue_wait()` 的条件检查与入队之间
   临时插入释放锁 + `sched_yield()` + 重新加锁 → 测试 10 秒超时（生产/消费
   丢最终唤醒）。

## 失败 / 修正记录

- **覆盖了原有 `include/wait.h`。** 首次新建 wait queue 头时误用了已有文件名
  `include/wait.h`，而该文件是启动阶段的 `wait_u32_at_least()` 轮询辅助头；
  构建时报 `wait_u32_at_least` 隐式声明。恢复原头文件，并把新 wait queue 放入
  `include/waitqueue.h`。
- **首次阶段 6 测试直接 panic：“control returned to idle without the main task”。**
  测试 setup 以 boot/idle task 的上下文调用 `sched_schedule()`；当主任务第一次
  在超时测试中睡下、其他测试任务也都阻塞时，idle 被重新调度，就会从 setup 的
  `sched_schedule()` 返回。正常内核此时应在 idle loop，测试 setup 也应该进入
  `cpu_idle_loop()`。修改测试 setup 后通过；这是测试入口对 idle 语义的使用问题，
  不是调度器丢任务。
- 没有其他未解释的运行期失败。

## 最终验证

最终代码上：

- `make test-phase6` 连续 5 次全部 PASS；
- `make test-phase5`、`test-phase4`、`test-phase3`、`test-phase2` 全部 PASS；
- `make test-matrix` 阶段 1a SMP=1/2/4 3/3 PASS；
- 正常启动 SMP=1、SMP=4 均进入 idle，无 panic；
- `make test-phase6 SMP=2` 被 Makefile 明确拒绝；
- 最终日志数据：`block: waits=128 consumed=128 mutex=128 mutex_done=2
  ticks=16 trap_sched=16`。

最终串口快照：`docs/logs/phase6-block-smp1.log`。

## 请重点审查

1. `task_block()` 只做已准备 BLOCKED 的调度步骤，条件检查/入队由上层锁保护；
   是否接受这个契约划分；
2. `wake_pending`/`on_cpu` 的状态机：BLOCKED current 被唤醒、trap 返回调度和
   `task_block()` 取消三条路径；
3. timer tick 扫描任务池并取 wait-queue 锁来清理超时；它仍不调度，但增加了
   ISR 工作量和锁约束；
4. wait queue 的“锁内回调”API 与 `wait_queue_signal_*()` 组合信号/唤醒；
   `wait_queue_update()+wake` 拆步接口是否保留；
5. mutex 的唤醒策略（只唤醒一个、无 handoff、可被解锁者再次抢到）是否需要
   在后续阶段改进；
6. 单核边界：跨 CPU 唤醒、`rq_lock`、SMP mutex 与 IPI 唤醒按计划留到 7b。


---

> 后续修订：阶段 6 的“扫描全部静态任务槽并取 wait-queue 锁”超时路径已在
> `smp-bridge` 中替换为每 CPU `sleepq` + 本地 `rq_lock`；`task_block()` 的
> `wake_pending` 取消分支也由调度器统一处理。阶段 6 的验收语义和日志保留，
> 新锁/唤醒契约见 `docs/adr/0009-smp-scheduler.md` 和
> `docs/stage-logs/smp-bridge.md`。
