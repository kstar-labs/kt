# ADR 0014: 任务状态按子系统分组

- 日期：2026-12-15
- 状态：接受
- 范围：`struct task` 的字段布局、初始化集中化和代码中字段路径
- 前提：`phase8-complete`

> 后续修订：任务生命周期新增 `struct task_exit_state exit`（见 ADR 0015）。
> 当前 `struct task` 顶层为 16 个字段、7 个子结构；本文其余内容保留这次
> 分组整理当时的分组边界与映射。

## 背景

`struct task` 从阶段 2 到阶段 8 持续增加字段：上下文切换、亲和性、
调度类、公平调度、RT、PI、等待队列、tick 超时、hrtimer、观测时间戳和
四组链表节点全部平铺在顶层，已经很难一眼看出某个字段属于哪个子系统。
问题不是字段的语义有误，而是结构边界不清楚：

- 调度器、等待队列、RT/PI 的维护者需要反复扫过整段字段；
- 新增字段容易只初始化一种 task（boot、AP idle、任务池）；
- 只看字段名不容易判断哪些状态受 `rq_lock`、条件锁或全局 PI 锁保护。

因此需要一次不改语义的结构整理：把状态按生命周期/子系统分组，并把默认
初始化集中到一个函数。

## 决策

1. **顶层只保留上下文、生命周期和身份字段**
   - `sp`、`stack_low`、`stack_high`：上下文切换和栈 canary；
     `sp` 仍在 offset 0（`arch/x86_64/switch.S` 的契约不变）。
   - `state`、`preempt_count`。
   - `entry`、`arg`、`id`、`name`（identity）。
2. **可变状态分成六组**
   - `struct task_cpu_state cpu`：
     `affinity`、`pinned`、`on_cpu`、`wake_pending`、`switching_out`。
   - `struct task_sched_state sched`：
     `class`、`weight`、`vruntime`、`runtime_ticks`、`policy`、
     `rt_priority`、`rt_slice`、`on_rq`、`yield_requested`、
     `rt_requeue_head`。
   - `struct task_pi_state pi`：
     `blocked_on`、`held_locks`、`priority`、`waiter_prio`。
   - `struct task_wait_state wait`：
     `queue`、`deadline_ticks`、`timed`。
   - `struct task_timing_state timing`：
     `wake_ns`、`hrtimer_deadline_ns`、`timer_irq_latency_ns`。
   - `struct task_link_state links`：
     `run`、`sleep`、`wait`、`hrtimer`。
3. **旧路径到新路径的映射**
   - `task->on_cpu` → `task->cpu.on_cpu`；同类：`pinned`、`wake_pending`、
     `switching_out`、`cpu_affinity` → `cpu.affinity`。
   - `task->sched_class` → `task->sched.class`；同类：`sched_policy`、
     `rt_priority`、`rt_slice`、`yield_requested`、`rt_requeue_head`、
     `on_rq`、`weight`、`vruntime`、`runtime_ticks`。
   - `task->pi_priority` → `task->pi.priority`；`pi_waiter_prio`、
     `pi_blocked_on`、`held_rt_mutexes` → `pi.waiter_prio`、
     `pi.blocked_on`、`pi.held_locks`。
   - `task->wait_queue`/`wait_timed`/`wait_deadline` →
     `task->wait.queue`/`wait.timed`/`wait.deadline_ticks`。
   - `task->wake_ns`/`hrtimer_deadline_ns`/`timer_irq_latency_ns` →
     `task->timing.*`。
   - `task->run_node`/`sleep_node`/`wait_node`/`hrtimer_node` →
     `task->links.run`/`sleep`/`wait`/`hrtimer`。
4. **公共初始化集中**
   - `kernel/task.c` 新增 `task_init_state()`，设置 boot、AP idle 和任务池
     三种来源的共同可变字段；调用者只设置 stack/sp、identity 以及类相关的
     初始策略。`task_create_rt_on()` 在此基础上设置 `sched.policy`、
     `sched.rt_priority` 和 `sched.class`。
   - 没有改变任何字段的同步保护或运行时语义。`links.wait` 仍可能和
     `links.run` 在“已入队但尚未清理 wait_node”的短暂窗口同时有效；这次
     分组不合并或复用任何节点。
5. **文档**
   - 当前 README 的“当前约定”使用新字段路径；历史阶段日志中的扁平字段名
     保留为当时实现快照，不再逐篇改写。
   - 新增本 ADR 记录分组边界和映射，当前代码与后续实现以本 ADR 和
     `include/task.h` 为准。

## 后果

- `struct task` 顶层字段从 38 个降到 15 个；每个子结构有明确职责。
- 代码访问路径变长（如 `task->cpu.affinity`），但归属更清晰；`link` 节点
  不再混杂在调度、等待和观测字段之间。
- 结构体布局、偏移和总大小发生变化；除 `sp` offset 0 外没有汇编依赖。
- 初始化重复减少，新增 task 状态字段时只需改 `task_init_state()` 和对应
  子结构。
- 没有增加/删除运行时功能，也没有改变锁顺序、状态机、公平/RT/PI 语义。

## 验证

- `make clean` 后完整回归；阶段 1a/2–7、phase 8a、RT order/wake/mutex/
  mutex-smp/rt-perf 全部通过。
- 静态断言 `offsetof(struct task, sp) == 0` 仍通过；栈 canary 和各阶段
  selftest 的 task/affinity/migration/canary 检查仍通过。
- 有 SMP 迁移和跨 CPU PI 测试覆盖字段布局变化后的路径。

## 请重点审查

1. 六个分组的边界是否合理；尤其 `pi` 是否应并入 `sched`，以及 `timing`
   是否应拆成“hrtimer 功能状态”和“观测”两部分。
2. `links` 的四个节点是否继续保持独立：`links.wait` 和 `links.run`
   的短暂并存是有意的，不能用 union 合并。
3. `task_init_state()` 是否覆盖了所有应从默认状态开始的字段；boot、
   AP idle、普通任务和 RT 任务的差异是否只保留在调用点。
4. 当前 README 使用新路径、历史阶段日志保留旧路径的文档策略是否可接受。
