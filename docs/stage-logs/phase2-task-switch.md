# 阶段 2：task 抽象与两个任务手工切换

- 日期：2026-12-15
- tag：`phase2-complete`
- 范围：最小 task、静态任务栈、上下文切换、初始栈帧/trampoline、
  canary 与 callee-saved 验收

> 协作说明：用户于 2026-12-15 明确选择“AI 写实现、用户审查”。本阶段按此执行，
> 放宽了 `docs/TASK_LEARNING_PLAN.md` §6.2 中 switch/调度器/锁由用户先写的默认分工；
> 下面的审查问题和契约供用户逐项检查。

## 实现

- `include/task.h` / `kernel/task.c`
  - `struct task`：`sp`、`stack_low`、`stack_high`、`state`、`entry`、`arg`、
    `id`、`name`；`sp` 固定在偏移 0，供切换汇编直接读写；
  - 静态 8 槽 task 池，每个任务独立 16 KiB 内核栈；
  - boot task 复用 boot stack，并记录其栈范围；
  - 每个栈最低 8 字节是 64-bit canary；
  - 状态机：`NEW`（池中空闲/未创建）→ `READY` → `RUNNING`；
  - `task_create()` 池满返回 NULL；`task_switch()` 断言 IF=0、
    prev RUNNING、next READY 和 next 有保存的 SP；
  - `task_bootstrap()` 调用任务入口；入口返回即 panic。
- `arch/x86_64/switch.S`
  - `arch_context_switch()` 保存/恢复 rbx、rbp、r12-r15 与 RSP；
  - `task_entry_trampoline()` 从 r12 取出 task 指针，检查 RSP 16 字节
    对齐后调用 `task_bootstrap()`。
- `arch/x86_64/task_switch.c`
  - `arch_task_init_context()` 生成新任务初始帧：
    r15、r14、r13、r12(=task*)、rbx、rbp、返回地址(trampoline)；
  - 检查 `stack_high` 对齐和最小栈空间。
- `kernel/task_selftest.c`
  - 创建任务 A/B，手工切换 20 轮；
  - 每轮通过 `arch_test_callee_saved()` 在切换前后安装/校验六种
    callee-saved 模式；
  - 返回 boot 后检查 switch 计数、callee check 计数、任务状态、
    boot/A/B 三个栈的 canary；
  - 打印 `TEST PASS: callee-saved`、`TEST PASS: stack-canary`、
    `TEST PASS: task-switch`。
- `include/arch/x86_64/switch.h` / `arch/x86_64/switch_test.S`
  - 切换 ABI 与测试 helper 声明；helper 返回发生变化的寄存器 bitmask，
    任务代码对非 0 mask panic。
- 构建/调度入口
  - `make test-phase2` 用 cmdline `selftest=task-switch` 运行阶段 2 验收，
    明确要求 `SMP=1`；
  - 目标对象名现在保留 `.c`/`.S` 扩展（见下面失败记录）；
  - `kernel/main.c` 根据 cmdline 的 selftest token 分派 phase1a/phase2/正常 idle；
  - 阶段 2 测试路径保持 IF=0，不启动 timer、不启用中断。
- console
  - 按 ADR 0003，不在阶段 2/3 加锁；本阶段任务不打印，只有 BSP 在任务返回后打印。

## 契约 / 不变量

- `struct task.sp` 在偏移 0；switcher 只读写该字段。
- 切换只保存 SysV callee-saved GPR 和 RSP；不保存 RFLAGS、FPU/SIMD、GS。
- `task_switch(prev, next)` 必须 IF=0；prev RUNNING、next READY；
  每次调用返回时，当前任务的状态已被切回方改为 RUNNING。
- 任务入口不得返回；本阶段没有 task exit/join。
- 初始帧 r12 保存 task 指针，trampoline 执行时 RSP 必须是 16 字节对齐；
  入口在调用 `task_bootstrap` 前重新确认这一点。
- canary 位于每个任务栈的最低地址；boot task 的 canary 位于 boot stack
  最低地址。
- 本阶段单 CPU、手工切换；没有 per-CPU `current`、RunQueue、调度器、
  timer 抢占或任务迁移。
- 任务池、栈都是静态的；没有动态分配，也没有任务回收。
- console 接口的当前契约仍是“调用者负责串行化”；阶段 4 前引入 console
  锁，异步 log 留待后续（ADR 0003）。

## 测试与结果

阶段 2：

```bash
make test-phase2
```

结果（PASS，且同一测试连续运行 5 次全部通过）：

```text
boot: BSP reached C (magic=0x2badb002 info=0x9500 flags=0x24f)
boot: cmdline "/home/ajax/Desktop/Project/Kernel/task-lab/build/smp1/kernel.bin selftest=task-switch"
cpu 0: online apic_id=0
smp: online=1/1
task: switches=20 callee_checks=20
TEST PASS: callee-saved
TEST PASS: stack-canary
TEST PASS: task-switch
```

原始串口日志：`docs/logs/phase2-task-switch-smp1.log`。

阶段 1a 回归：

```bash
make test-matrix
```

结果：`SMP=1/2/4` 3/3 PASS，没有破坏 AP/IPI/idle 验收。

负向验证（测试本身能抓错）：

- 临时在 `arch_context_switch()` 恢复寄存器后故意清掉 r13：
  `PANIC: task 1: callee-saved check failed mask=0x8`，harness 判 FAIL；
- 临时在创建 task A 后把它的栈 canary 写成 0（模拟栈损坏）：
  `PANIC: task-a stack canary corrupted`，harness 判 FAIL；
- `make test-phase2 SMP=2` 被 Makefile 明确拒绝：`test-phase2 requires SMP=1`。

## 失败与修复

**构建失败**：最初同时有 `arch/x86_64/switch.c` 和 `arch/x86_64/switch.S`，
旧的 Makefile 把两者都映射到 `build/smp1/obj/arch/x86_64/switch.o`，链接报
`multiple definition of arch_task_init_context`，且汇编符号
`arch_context_switch` / `task_entry_trampoline` 丢失。

**修复**：

- C 文件改名为 `arch/x86_64/task_switch.c`；
- Makefile 对象名保留源文件扩展（`foo.c.o` / `foo.S.o`），从结构上避免
  同名 C/汇编再碰撞；
- 改名后残留的旧 `.d` 仍把 `switch.o` 依赖到已不存在的 `switch.c`，
  必须 `make clean` 后重建 —— 这是头文件/文件名依赖也要清理一次的例子。

## 风险 / 待观察

- 没有 scheduler/current；阶段 3 需要加 per-CPU `current` 和 run queue，
  并明确调度器调用 `task_switch` 时的 IF/状态契约。
- 没有 task exit/join，任务入口回退路径会 panic；任务池槽位不回收。
- 不保存 RFLAGS/FPU/SIMD；阶段 4 的 trap frame/抢占需要完整的现场语义。
- 阶段 2 测试明确限制 SMP=1；不能把它当作 SMP 任务切换验收。
- boot task 仍用 boot stack；阶段 3 需要决定 idle task/栈所有权。
- canary 只在栈底，不能检测越界到相邻任务栈的中间区域；后续如有需要
  再加 guard/边界检查。
- callee-saved 测试 helper 会短时间把 rbp 等寄存器改成模式值，依赖 SysV
  ABI 下被调函数不依赖这些寄存器初始值；当前 C/编译器配置符合。
- console 仍未加锁；阶段 4 的 timer 抢占前必须先完成 ADR 0003 的门禁。

## 供审查的问题

1. 为什么上下文切换只保存 rbx/rbp/r12-r15 和 RSP，而不保存 RFLAGS？
2. 为什么新任务初始帧用 r12 传 task 指针，而不是直接放 rdi？
3. 为什么 trampoline 先检查 RSP 对齐再调用 C？
4. canary 为什么放在栈底，boot task 的 canary 为什么也能用同一机制？
5. 如果 `task_switch` 在 IF=1 时被调用，会发生什么？当前实现如何拒绝？
6. 阶段 3 如何在不改变这个切换 ABI 的情况下加入 per-CPU `current`、
   run queue 和调度器？哪些状态不能放错层？

下一步是阶段 3：per-CPU current/run queue、协作式调度器、yield/schedule。
console 串行化按 ADR 0003 留到阶段 4 启用 timer 抢占之前。
