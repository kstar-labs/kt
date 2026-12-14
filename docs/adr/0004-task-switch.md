# ADR 0004: 阶段 2 task 与上下文切换 ABI

- 日期：2026-12-15
- 状态：接受
- 范围：阶段 2（task 抽象 + 两个任务手工切换）

> 后续修订：ADR 0015 新增 `TASK_STATE_DEAD`、`task_exit()`/`task_join()` 与
> 静态槽回收；任务入口现在可以返回，返回等价于 `task_exit(0)`。本文的
> 上下文切换 ABI 和栈约束保持不变。

## 背景

阶段 2 的目标不是调度器，而是先证明上下文切换本身正确：
两个内核任务各自有栈，能保存/恢复 callee-saved 寄存器与 SP，
新任务的初始帧能进入自己的 trampoline，并且栈不被破坏。

计划原定 switch 由用户手写；2026-12-15 用户明确改为“AI 写、用户审查”，
因此本 ADR 记录实现契约，供后续阶段和审查使用。

## 决策

1. **`struct task` 的最小字段：**
   `sp`（必须是第一个字段，供汇编按偏移 0 读写）、`stack_low`、`stack_high`、
   `state`、`entry`、`arg`、`id`、`name`。
   每任务内核栈来自静态 16 KiB 池；boot task 使用 boot stack。
   栈的最低 8 字节是 canary（`stack_low`），初始帧在栈顶。
2. **状态机和显式切换：**
   `NEW` 是池中空闲槽；`task_create()` 后为 `READY`；运行中为 `RUNNING`。
   `task_switch(prev, next)` 要求 `prev` RUNNING、`next` READY、IF=0，
   切换前改状态，切换后由被切回的一方看到自己的 RUNNING 状态。
   本阶段没有全局/per-CPU `current`，调用者显式给出两个 task 指针。
3. **上下文切换 ABI：**
   只保存 SysV callee-saved GPR（rbx、rbp、r12-r15）与 RSP，因为它发生在
   普通 C 函数调用边界；不保存 RFLAGS、FPU/SIMD 或 GS（per-CPU）。
   任务运行期间 IF=0；阶段 4 的 trap frame 才负责完整现场。
4. **新任务初始帧：**
   帧从低到高为 r15、r14、r13、r12(=task*)、rbx、rbp、返回地址
   (`task_entry_trampoline`)。切换的 `ret` 跳到 trampoline；trampoline
   把 r12 传给 rdi，检查 RSP 为 16 字节对齐后调用 `task_bootstrap()`，
   后者调用 `entry(arg)`。任务入口不得返回；返回即 panic/停机。
5. **池与生命周期：**
   静态池满时 `task_create()` 返回 NULL；没有 task destroy/exit/join，
   不给任务动态分配栈；任务 id 单调递增（boot task id=0）。
6. **验收与测试：**
   任务 A/B 用专用 callee-saved 测试 helper 手工切换 20 轮；
   helper 在切换前后安装/校验六种寄存器模式；每任务栈 canary 与 boot stack
   canary 在切换后检查；`task_switch` 断言 IF=0 和状态；`make test-phase2`
   强制 SMP=1，且 Fault Injection 已验证测试能抓到寄存器破坏和 canary 破坏。

## 后果

- 阶段 3 必须加入 per-CPU `current` 与 run queue，但可以复用本
  `task_switch(prev,next)` 作为调度器的底层操作；调度器调用它时仍须 IF=0。
- 任务入口不能 return，没有 task exit/join；任务池槽位不会回收。
- 没有任务迁移/SMP 调度；阶段 2 的 selftest 明确拒绝 SMP!=1。
- 没有 RFLAGS/FPU/SIMD 保存；阶段 4 引入 trap frame、timer 和抢占时
  需要重新定义完整现场和上下文规则。
- boot task 仍用 boot stack；阶段 3 的 idle task/栈所有权需要单独决定。
- console 仍按 ADR 0003 延后到阶段 4；本阶段任务不打印。
- 静态 task 池/栈不能溢出池外；未来需要 guard/或动态策略时再设计。
