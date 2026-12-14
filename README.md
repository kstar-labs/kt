# task-lab

Avatar OS task 专项学习项目：用 **x86_64 + QEMU/KVM** 做一个 kernel-only（只有内核线程）的小内核，逐阶段学习任务切换、调度、中断、锁与 RT。

学习计划主入口：[TASK_LEARNING_PLAN.md](TASK_LEARNING_PLAN.md)（从 Avatar 仓库复制的一份工作副本）。
概念与 Avatar 实现参考：`/home/ajax/Desktop/Project/Kernel/avatar-next/docs/EXECUTION_MODEL.md`。

## 当前状态

阶段 1a 进行中。当前完成的是第一个切片：**BSP 从 Multiboot1 启动到 C 环境、串口和自动化测试基线**。

已实现：

- Multiboot1 32 位保护模式 → 64 位长模式；
- 恒等映射：0..1 GiB 用 2 MiB 页；IOAPIC/LAPIC 的 2 MiB 窗口映射为 uncached；
- GDT（32/64 位 code + data）、BSS 清零、静态 16 KiB 启动栈；
- COM1 串口、`console_printf`、`panic`；
- 通过 cmdline 触发的 `boot-serial` selftest；
- QEMU/KVM 测试脚本：串口协议、超时、PASS/FAIL 判定、`SMP=1/2/4`。

尚未实现（阶段 1a 后续）：

- IDT 与基本异常处理；
- LAPIC 初始化、IPI；
- AP trampoline、INIT-SIPI、按核栈与 per-CPU GS；
- 每核 idle。目前所有 vCPU 都只启动了 BSP，AP 停在 wait-for-SIPI。

## 构建、运行与测试

要求：`gcc`、GNU `make`、`qemu-system-x86_64`、Python 3、`/dev/kvm`（当前用户需在 `kvm` 组）。

```bash
make                       # 构建 build/kernel.bin
make run SMP=1             # 交互运行，串口在 stdio；Ctrl-A x 退出 QEMU
make test SMP=1            # boot-serial 自动验收
make test-matrix           # SMP=1,2,4 依次跑同一验收
make clean
```

`make run` 当前只启动 BSP：打印启动信息后停在 `cli; hlt`，没有 selftest 时不会主动退出。

`make test` 的判定规则：

- 内核通过 `selftest=boot-serial` 启动 selftest，检查 Multiboot magic、内存信息和 cmdline 后，打印
  `TEST PASS: boot-serial`；
- 内核通过 QEMU `isa-debug-exit` 以状态 0 结束，QEMU 进程退出码必须为 1；
- 串口日志必须包含 `boot: BSP reached C` 与 `TEST PASS: boot-serial`，且不能包含 `PANIC:`；
- 任何超时、异常退出、panic 或缺少预期输出都判 FAIL。

## 目录

```text
TASK_LEARNING_PLAN.md   学习计划
arch/x86_64/            手写汇编、链接脚本、平台相关 C（boot、platform exit）
include/                公开契约头、类型、串口/控制台/panic/Multiboot 定义
driver/                 串口驱动
kernel/                 启动后的 C 代码（console、panic、main）
lib/                    最小 string/mem 函数
tests/qemu_harness.py   QEMU 启动、日志收取与 PASS/FAIL 判定
docs/adr/               设计决策
docs/stage-logs/        阶段日志（实现、失败、修复、观察）
logs/                   里程碑原始测试日志快照
```

## 当前约定

- 只支持 x86_64，Ring 0，无用户态；所有内存都是静态的，暂不引入分配器。
- 编译关闭 red zone、SSE/MMX/x87，避免内核隐式依赖 FPU/SIMD 上下文。
- 手写汇编只在 `arch/x86_64/`；通用 C 代码不写 inline asm。
- 本切片不引入调度器、锁、等待队列，也不提前引入下一阶段功能。
- 学习分工：启动/测试/日志等样板可以由 AI 生成；后续最关键的 **switch、调度器、锁与等待队列** 由用户先写一版，AI 做审查、测试和解释。
