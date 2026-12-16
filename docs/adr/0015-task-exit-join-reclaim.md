# ADR 0015: 任务退出、join 与静态槽回收

- 日期：2026-12-15
- 状态：接受
- 范围：任务生命周期状态、退出/join API、静态任务槽回收、任务池并发保护
- 前提：`phase8-complete` 与任务状态分组整理（ADR 0014）

## 背景

在本决定之前，`struct task` 只有 `NEW / READY / RUNNING / BLOCKED` 四个状态，
任务入口不允许返回，静态任务池也没有回收路径。这样做的后果是：

- 任务无法结束，控制器只能让 worker 永久 park；任何“有限工作”的 vCPU/worker
  都只能复用同一批永不退出的任务；
- 任务槽和 16 KiB 内核栈永不释放，任务数量是创建时的一次性预算；
- 无法判断一个退出任务什么时候已经真正离开 CPU，也就无法安全复用它的栈；
- 未来如果在上面做 bare VM，vCPU 任务和辅助任务的创建/退出/回收将没有基础
  生命周期。

任务退出不能简单地“置 DEAD 后立刻回收”。Avatar OS 的
`SMP_TASK_EXIT_STACK_REUSE` 记录了真实事故：DEAD 并不等于任务已经离开内核栈；
父任务在子任务真正切换出去之前回收栈/TCB，SMP 上会踩坏仍在使用的栈。因此
本项目的设计必须把“逻辑死亡”和“资源可回收”分成两个时刻，并且回收判定要落在
真正切出 CPU 的 switch-out 签收上。

## 决策

1. **新增 `TASK_STATE_DEAD`；入口返回成为正常退出路径**
   - 任务入口可以返回；`task_bootstrap()` 在入口返回后调用 `task_exit(0)`。
   - 显式退出调用 `task_exit(status)`；任务进入 `TASK_STATE_DEAD` 后不再入任何
     调度队列，也不能被唤醒或迁移。
   - `task_exit()` 是 `NORETURN`：置 DEAD 后调用 `sched_schedule()`，由调度器切换
     到下一个任务。

2. **DEAD 不等于可回收；switch-out 签收后发布 `exit.done`**
   - `task_exit()` 在本地 `rq_lock` 下写入 `exit.status` 和 `state=DEAD`，然后
     切换到下一个任务；此时不唤醒 joiner。
   - 下一个任务一开始执行就调用 `sched_finish_switch()`。该函数在本地
     `rq_lock` 下清除上一任务的 `cpu.switching_out` 和 `cpu.finish_task`；确认
     上一任务为 DEAD 后，释放 `rq_lock`，再调用 `task_exit_ready()`。
   - `task_exit_ready()` 在全局 join wait-queue 锁下设置 `exit.done=true` 并唤醒
     joiner。到这一刻，退出任务已经真正换到 next 的栈，旧栈/TCB 才能被复用。
   - 本设计复用已有的 `sched_finish_switch()` 签收点，不新增架构相关
     `switch_done` 字段；该签收点在 `task_bootstrap()` 或现有任务恢复后的
     post-switch 路径执行，等价于 Avatar OS 的 switch_done 语义。

3. **`task_join(target, &status)` 显式回收静态槽**
   - 目标必须是静态任务池中的 live（READY/RUNNING/BLOCKED）或 zombie
     （DEAD）任务；self、idle、NEW/已回收、已被其他 joiner claim 的目标返回
     `false`。
   - joiner 必须先通过 `task_pool_lock` claim 目标，再在全局 join wait-queue 上
     等待 `exit.done`；等待没有超时，也不能取消。
   - 成功回收时，在 `task_pool_lock` 下验证目标 DEAD、`exit.done=true`、
     `cpu.on_cpu=false`、`cpu.switching_out=false`，检查栈 canary，然后把槽位
     恢复为 `TASK_STATE_NEW` 并清空 entry/arg/id/name/sp 等 identity；栈内容
     留给下一次 `task_create()` 覆盖。
   - 回收是显式的：没有父任务关系、孤儿扫描或自动 reaper；未 join 的 DEAD 任务
     会一直占着槽位。这样 joiner 的 `struct task *` 在 join 返回前保持有效；
     join 成功后旧指针失效，调用者不能继续使用。任务池按槽位地址识别任务且
     没有 generation：槽位被后续 task_create() 复用后，旧指针与新任务无法
     区分，再调用 task_join() 存在 ABA 风险，调用者必须彻底丢弃已 join 的指针。

4. **任务池由全局锁保护**
   - `kernel/task.c` 新增静态 `task_pool_lock`。槽位分配与初始化、
     `task_join()` 的 claim、以及回收复位都在该锁下完成。
   - 这把锁只覆盖槽位生命周期，不与 `rq_lock` 嵌套；任务状态切换仍由所属 CPU
     的 `rq_lock` 保护。`task_create()` 不再假定只能从 BSP 的单一创建者发起，
     但当前验收仍是 CPU0 controller 创建、CPU1 worker 退出并被 join。

5. **退出/join 的锁顺序和上下文约束**
   - `task_exit()` 要求普通 RUNNING 非 idle 任务、`preempt_count=0`、IF=1；
     在 `rq_lock` 下发布 DEAD。它不持有 `task_pool_lock`。
   - joiner 的 wait-queue 路径保持 condition lock -> target `rq_lock` 的顺序。
     `sched_finish_switch()` 必须先释放 `rq_lock`，再进入 `task_exit_ready()` 的
     join wait-queue；不能反向持锁。
   - `task_pool_lock` 只包围内存槽位状态变化，不调用任何会 sleep 的函数。
   - `sched_finish_switch()` 在 `task_exit_ready()` 之后才恢复中断 flags；通知
     本身不调度，只发布状态和唤醒 joiner。

6. **退出资源清理的边界**
   - 持有 `rt_mutex` 时 `task_exit()` 直接 panic，避免把 PI 图留在 DEAD owner 上。
   - 普通 `mutex`、wait queue 对象没有集中持有计数，必须由任务在退出前自行
     释放；本决定不做自动释放，也不声称能检测普通 mutex 遗留。
   - `task_pool_lock` 的槽位回收和栈 canary 检查不能替代上层资源清理。

7. **文档和字段布局**
   - `struct task` 新增 `struct task_exit_state exit`，包含 `status`、`done`、
     `claimed`；顶层字段为 16 个，分组为 7 个。
   - ADR 0014 记录的分组边界保留，另加后续修订说明；当前字段布局见
     `include/task.h`。

## 后果

- 任务入口可以返回，有限工作可以使用 `task_exit()` 结束并交出退出码。
- 静态栈/任务槽在 SMP 上可以安全回收；64 轮连续创建/回收和跨 CPU join 验证了
  DEAD→签收→回收的时序。
- 任务池增加了全局 `task_pool_lock`，创建/回收路径变慢，但槽位状态和 identity
  不再有并发竞态。
- 仍未实现：join 超时/取消、父任务/自动回收、任务生成号或引用计数、普通
  mutex 自动释放、sigkill/取消、运行中任务迁移和用户态/地址空间。
- 该生命周期为未来 bare VM 的 vCPU/辅助任务提供基础，但 VM 本身尚未开始。

## 验证

- `make test-task-exit-matrix`：SMP=1 和 SMP=4 各启动一次；覆盖入口返回、显式
  exit status、blocking join、join 已退出 zombie、64 轮超过池容量的创建/回收、
  self/idle/double join 拒绝。SMP=4 时 worker 在 CPU1、controller 在 CPU0。
- 额外连续运行 10 次 SMP=4 生命周期测试，并额外手动跑了一次 SMP=8，全部
  通过。
- 完整 clean 回归包含既有阶段 1a/2–7、phase 8a、RT 测试以及两次 lifecycle
  测试；最终结果全部 PASS。详见 `docs/stage-logs/task-lifecycle.md`。

## 请重点审查

1. 逻辑死亡（DEAD）与可回收（`exit.done`）分离的时机是否正确；切换签收点
   放在 `sched_finish_switch()` 是否足够。
2. 一个 joiner claim 语义、join 成功后旧指针失效的策略是否适合后续 vCPU/
   task 管理；是否需要引入 generation/引用计数。
3. `task_pool_lock` 与 `rq_lock`、join wait-queue 锁的边界和顺序是否可接受。
4. 入口返回、持锁退出、普通 mutex 必须由调用者释放等约束是否符合后续
   bare VM 的使用方式。
