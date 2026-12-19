# 阶段 1a-2：IDT 与基本异常入口

- 日期：2026-12-15
- tag：`phase1a-2-idt`
- 范围：BSP 的 IDT、256 个向量存根、统一 trap frame、INT3 自测

## 实现

- `arch/x86_64/exception.S`
  - 为向量 0..255 生成存根；带 error code 的异常（8/10/11/12/13/14/17/21/29/30）
    由 CPU 压 error code，其余存根压一个 0 占位；
  - 统一入口保存 15 个通用寄存器，`trap_frame` 布局与
    `include/trap.h` 一致；
  - 调用 `trap_dispatch(trap_frame *)` 后用 `IRETQ` 返回。
- `arch/x86_64/trap.c`
  - 建立 256 项 IDT，全部使用 64 位内核中断门（selector 0x10，type 0x8E）；
  - 保存 IDTR 并加载；安装后屏蔽 legacy 8259 PIC；
  - `#BP`（INT3）打印现场并返回，用于验证 trap frame 保存/恢复；
  - 其它 CPU 异常打印现场后 panic；未知外部向量 panic（当前没有启用任何 IRQ）。
- `include/trap.h`
  - trap frame 结构与向量号；用 `STATIC_ASSERT` 固定 C 布局与汇编一致。
- `kernel/main.c`
  - 启动早期执行 `idt_init()`；selftest 路径执行 `trap_breakpoint_test()` 并检查
    INT3 能返回。

## 不变量 / 契约

- 中断门 DPL=0，进入 handler 时 IF=0；handler 不调度、不睡眠。
- `#BP` 返回前不改变被中断现场；其它异常是致命错误，不能返回。
- trap frame 的 `vector/error_code` 位置固定为 120/128 字节；C 与汇编不一致时
  编译期断言失败。
- 目前还没有 per-CPU、LAPIC、IRQ 使能；这些留给后续切片。

## 测试

```bash
make test
```

结果（`SMP=1`，PASS）：

```text
boot: cmdline "/home/ajax/Desktop/Project/Kernel/task-lab/build/kernel.bin selftest=boot-serial"
trap: breakpoint vector=3 rip=0x2004b5
TEST PASS: interrupts
TEST PASS: boot-serial
RESULT: PASS
```

测试期望新增了 `trap: breakpoint`（证明 handler 打印过）和
`TEST PASS: interrupts`（证明 INT3 经 IDT 进入并返回），原有
`boot: BSP reached C`、`TEST PASS: boot-serial` 保持不变。原始日志：
`docs/logs/phase1a-2-idt-smp1.log`。

## 下一步

加入 per-CPU 与 GS base、LAPIC 初始化、自 IPI、idle，然后开始 AP。
