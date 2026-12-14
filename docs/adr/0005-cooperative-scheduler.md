# ADR 0005: 阶段 3 协作式调度器

- 日期：2026-12-15
- 状态：接受
- 范围：阶段 3（SMP=1 的 per-CPU current、run queue、idle 与 FIFO yield 调度）

## 背景

阶段 2 只有显式 `task_switch(prev, next)` 的手工切换，没有任何调度决策。
阶段 3 要把它变成调度器：有 per-CPU 的 current/run queue/idle，任务通过
`yield()` 让出，4 个任务能轮转；仍然没有 timer、中断抢占、等待队列、
mutex 或 task exit。用户继续采用“AI 写实现、用户审查”的协作方式。

console 锁仍按 ADR 0003 留到阶段 4 启用 timer 抢占之前，本阶段没有改变
console 的调用约定。

## 决策

1. **per-CPU 调度状态放在 `struct cpu`：**
   `current`、`idle_task`、`list_t runq` 全部从 `this_cpu()` 读取，不建立
   全局 current/队列镜像。`struct task` 增加 `list_node_t run_node`；
   `sp` 仍在偏移 0。run queue 使用从 Avatar 移植的
   `include/list.h`（`list_t/list_node_t`）；最初版本使用自写单链
   `on_rq/rq_next`，list-port 后移除，链表成员关系是唯一队列归属依据。
2. **CPU0 的 idle task 就是 boot task。**
   `sched_init(&task_boot)` 把当前正在运行的 boot task 同时设为 current 和
   idle_task。它使用 boot stack，不额外创建 idle task 或 idle 栈。
   正常 BSP idle 路径先初始化该调度器状态，再由 boot/idle task 进入
   `cpu_idle_loop()`。阶段 3 只在 CPU0 初始化调度器；AP 仍使用阶段 1a 的
   direct idle loop，验收要求 SMP=1。后续若改变 boot stack 的归属或扩展
   SMP 调度，需要重新设计每核 idle task/栈。
3. **run queue 与状态的唯一归属：**
   - 非 idle 的 READY 任务通过 `run_node` 挂在 FIFO run queue 上；
   - 当前 RUNNING 任务不在 run queue 上；
   - idle task 在该核上永不入队；它不运行时为 READY、运行时为 RUNNING；
   - `sched_enqueue()` 要求任务 READY、未入队、非 idle、非 current；
   - `sched_rq_push()`/`sched_rq_pop()` 用 `list_contains`/`list_*` 检查
     这些不变量，出错即 panic。
4. **调度语义：**
   `sched_schedule()` 要求 IF=0、current RUNNING 且不在队列上。
   若 current 不是 idle，则置 READY 并追加到队尾；然后从队头取下一个，
   队空则取 idle。若 next == current，只恢复 RUNNING，不切换；否则校验
   next 为 READY 且有保存的 SP，若 current 是 idle 则把 idle 置 READY，
   更新 current 和状态后调用 `task_switch_raw()`。`sched_yield()` 直接
   调用 `sched_schedule()`。本阶段没有 timer、need_resched 或抢占入口。
5. **状态检查与上下文切换分层：**
   新增 `task_switch_raw()` 只检查指针与 IF 并调用 `arch_context_switch()`；
   任务状态和 run queue 由调度器维护。阶段 2 的 `task_switch()` 保留为
   手动状态检查版本，阶段 2 回归测试不变；调度器不使用它。
6. **idle 回退的验收边界：**
   阶段 3 没有 block/exit，因此正常路径无法把“正在运行的非 idle 任务”
   变成不可运行。验收在调度器初始状态（idle task 为 current、run queue
   为空）调用 `sched_schedule()`，确认不切换并保持 idle；同时检查
   idle_task 指针。非 idle current 因 block/exit 回到 idle 的路径，等后续
   阶段引入相应状态后再验证。
7. **验收实现：**
   `selftest=sched` 创建 4 个 worker，每个通过 `sched_yield()` 跑 5 轮；
   最后一个 worker 校验每个任务恰好 5 次、队列长度为 3、当前 worker
   RUNNING、其他 worker READY 且在队列上、boot/idle task READY 且不在队列、
   栈 canary、LAPIC timer 仍 masked、IF=0；另外执行一轮 list API 自检
   （`TEST PASS: list`）。负向注入验证：临时让某个 worker 的 requeue
   丢失，测试必须以队列长度错误失败。`make test-phase3` 显式拒绝 SMP!=1。

## 后果

- 阶段 4 需要把 timer ISR 的 `need_resched` 与 trap 返回路径接到
  `sched_schedule()`；当前调度器要求 IF=0，idle 的正常 `sti; hlt` 路径
  不能直接调用调度器。
- `sched_schedule()` 目前拒绝非 RUNNING current；block/exit 需要新的
  非 READY 状态和“不重新入队”的调度路径。
- AP 还不是调度器的 task 上下文；SMP 调度、每 AP idle task、迁移都未实现。
- fair/RT 多调度类、锁、等待队列、mutex 仍未实现。
- CPU0 idle 使用 boot stack；阶段 4 如果 boot stack 生命周期变化，必须重新
  审视 idle 栈所有权。
- console 仍没有锁，阶段 4 启用 timer 抢占前必须先完成 ADR 0003 的串行化。
- 阶段 2 的手动 `task_switch()` 与调度器的 `task_switch_raw()` 并存；
  未来如果手动 selftest 迁移到调度器路径，可以收敛这两个接口。
