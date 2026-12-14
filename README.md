# task-lab

Avatar OS task 专项学习项目：用 **x86_64 + QEMU/KVM** 做一个 kernel-only（只有内核线程）的小内核，逐阶段学习任务切换、调度、中断、锁与 RT。

学习计划主入口：[TASK_LEARNING_PLAN.md](TASK_LEARNING_PLAN.md)（从 Avatar 仓库复制的一份工作副本）。
概念与 Avatar 实现参考：`/home/ajax/Desktop/Project/Kernel/avatar-next/docs/EXECUTION_MODEL.md`。

## 当前状态

**阶段 1a 已完成**。里程碑 tag：

- `phase1a-1-boot-serial`：BSP 到 C、串口、测试基线；
- `phase1a-2-idt`：IDT、trap frame、基本异常；
- `phase1a-3-lapic`：per-CPU GS、LAPIC、自 IPI、idle 原语；
- `phase1a-complete`：AP 启动、每核栈、等待上线、跨核 IPI 与 idle 验收。

已实现：

- Multiboot1 32 位保护模式 → 64 位长模式；
- 恒等映射：0..1 GiB 用 2 MiB 页；IOAPIC/LAPIC 的 2 MiB 窗口映射为 uncached；
- GDT、BSS 清零、静态启动栈、COM1 串口、`console_printf`、`panic`；
- 256 项 IDT、统一 trap frame、`#BP` 返回路径、致命异常现场打印；
- per-CPU 控制块、`IA32_GS_BASE` 指向本核 `struct cpu`、每核计数器与栈；
- xAPIC 初始化、固定 IPI、INIT/SIPI、EOI；
- AP 低地址 trampoline（实模式 → 32 位 → 长模式）、每核栈、AP C 入口、
  顺序 INIT-SIPI、等待 online、BSP→AP IPI 计数验证、每核 idle；
- QEMU/KVM 测试脚本：串口协议、超时、PASS/FAIL、`SMP=1/2/4` matrix、
  per-CPU online 行与唯一 APIC ID 检查。

阶段 2 及之后的 task/switch/调度器、timer 抢占、锁、等待队列等尚未开始。

## 已知限制（阶段 1a 的明确假设）

- `SMP` 是编译期配置；每个 SMP 值使用独立构建目录 `build/smp<N>/`。
- AP 启动假设 firmware 暴露的 LAPIC ID 为 `0..N-1`，且等于逻辑 CPU 编号。
  没有解析 ACPI MADT/MP table；非默认 QEMU 拓扑或非 0 BSP APIC ID 不保证可用。
- 只有固定 IPI，没有定时器中断；LVT timer/LINT0/LINT1/APIC error 与
  legacy 8259 PIC 全部 masked。PIT 只用于 BSP 的启动延时和超时轮询。
- BSP 启动完成后进入 `cpu_idle_loop()`；`make test` 路径的 idle 验证
  由 BSP 的一次 `sti; hlt` 唤醒 + AP 的 idle 计数组成。
- 没有 TSS/IST、用户态、每任务地址空间；除 `#BP` 外的异常都按 fatal 处理。
- 低地址 `0x7000..0x7FFF` 被 AP trampoline/mailbox 占用；未来分配器必须避开。
- 启动阶段的串口输出靠“BSP 等 AP online 后才继续”的顺序保证不交叉，
  还没有 console 锁。调度器引入并发后需要重新处理。
- GDT/页表/IDT 目前是共享的全局结构；没有每 CPU 的 TSS 或页表。

## 构建、运行与测试

要求：`gcc`、GNU `make`、`qemu-system-x86_64`（q35 + KVM）、Python 3、
`/dev/kvm`（当前用户需在 `kvm` 组）。

```bash
make                       # 构建 build/smp1/kernel.bin（默认 SMP=1）
make run SMP=4             # 交互运行，串口在 stdio；Ctrl-A x 退出 QEMU
make test SMP=4            # 阶段 1a 全量 selftest
make test-matrix           # SMP=1,2,4 依次跑同一 selftest
make clean
```

`make run` 会启动所有 CPU：每核打印自己的 APIC ID，BSP 打印 online 总数，
随后所有核进入 idle（`sti; hlt`）；没有 selftest 时不会主动退出。

`make test` 通过 cmdline 中的 `selftest=boot-serial` 触发验收，要求：

- 每个 CPU 打印自己的 `cpu <n>: online apic_id=<id>` 行，APIC ID 互不重复；
- 串口日志包含以下 marker：
  `smp: online=N/N`、`TEST PASS: smp-online`、`TEST PASS: per-cpu`、
  `TEST PASS: interrupts`、`TEST PASS: ipi`、`TEST PASS: idle`、
  `TEST PASS: boot-serial`；
- 内核通过 QEMU `isa-debug-exit` 以状态 0 结束，QEMU 进程退出码必须为 1；
- 不能包含 `PANIC:`；任何超时、异常退出、panic 或缺少预期输出都判 FAIL。

selftest 的判定主要使用计数器（online/self_ok/ipi_count/idle_count），
时间只用于启动延时和失败超时；不是用“等 N 毫秒”作为正确性依据。

## 目录

```text
TASK_LEARNING_PLAN.md    学习计划
arch/x86_64/             启动、异常入口、AP trampoline、LAPIC、延时、链接脚本
include/                 公共契约头（cpu/trap/lapic/...）与 arch/x86_64/ 架构原语
driver/                  串口驱动
kernel/                  cpu、selftest、console、panic、main
lib/                     最小 string/mem 函数
tests/qemu_harness.py    QEMU 启动、日志收取、PASS/FAIL 判定
docs/adr/                设计决策（0001 启动；0002 SMP bring-up）
docs/stage-logs/         阶段日志（实现、失败、修复、观察）
logs/                    里程碑原始测试日志快照
```

## 当前约定

- 只支持 x86_64，Ring 0，无用户态；所有内存都是静态的，暂不引入分配器。
- 编译关闭 red zone、SSE/MMX/x87，避免内核隐式依赖 FPU/SIMD 上下文。
- 手写汇编只在 `arch/x86_64/`；通用 C 代码不写 inline asm。
- 所有 per-CPU 状态都在 `struct cpu`，通过 `this_cpu()`（GS 基址）访问；
  不允许为了方便改成全局变量。
- 中断入口只做计数/EOI 或 panic，不调度、不睡眠；`#BP` 是当前唯一会返回的异常。
- 每个小阶段先写清契约和验收，再实现；改 SMP 等编译配置必须用独立构建目录，
  不能复用不同配置的 `.o`。
- 学习分工：阶段 1a 的启动/测试/日志样板由 AI 生成；阶段 2 的
  **switch、调度器、锁与等待队列** 将由用户先写一版，AI 做审查、测试和解释。
