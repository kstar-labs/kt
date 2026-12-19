# 阶段 1a-3：per-CPU、GS base、LAPIC 与自 IPI

- 日期：2026-12-15
- tag：`phase1a-3-lapic`
- 范围：BSP 的 per-CPU 状态、xAPIC 初始化、LAPIC 自发 fixed IPI、idle 原语

## 实现

- `include/cpu.h` / `kernel/cpu.c`
  - `struct cpu` 每核一份，`self` 字段固定在偏移 0；
  - `this_cpu()` 通过 `GS:0` 取得当前 CPU 控制块，`IA32_GS_BASE` 指向该块；
  - BSP 先安装 GS base，再加载 IDT，确保异常 handler 可以安全使用 per-CPU 状态；
  - `online`/`self_ok` 用 release 存储发布；计数器由对应 CPU 自己更新。
- `include/arch/x86_64/cpu.h`、`msr.h`
  - GS base 设置、`rdmsr/wrmsr`、关中断、`sti; hlt`、`pause`、读 CR2 等架构原语；
  - 手写 asm 继续只放在 `arch/x86_64/`。
- `arch/x86_64/lapic.c`
  - 从 `IA32_APIC_BASE` 读取 LAPIC 基址，只接受 xAPIC 模式；
  - 初始化时先屏蔽 timer/LINT0/LINT1/error，再设置 TPR 和 SVR；
  - `lapic_send_ipi()` 使用 fixed、physical destination、level assert；
  - 发送后等待 ICR delivery-status 清零。
- `arch/x86_64/trap.c`
  - 向量 `0xF0`：本核 `ipi_count++` 后发送 EOI；
  - 向量 `0xFF`：本核 `spurious_count++`，**不发 EOI**；
  - `#BP`：本核 `breakpoint_count++` 并打印现场；
  - 其它异常打印（#PF 额外打印 CR2）后 panic。
- `kernel/main.c`
  - BSP 依次执行 `cpu_init_local(0)`、`idt_init()`、`cpu_init_bsp()`；
  - 正常启动路径进入 `cpu_idle_loop()`（`sti; hlt` 循环）；
  - selftest 路径：INT3、自 IPI、`sti; hlt` 唤醒、打印 PASS。

## 不变量 / 契约

- `GS_BASE` 指向 `struct cpu`，且 `self` 必须在偏移 0；
  `STATIC_ASSERT(offsetof(struct cpu, self) == 0)` 保护该契约。
- 进入 IDT handler 时 IF=0；handler 只更新本核计数或 panic，不调度、不睡眠。
- fixed IPI 处理完必须 EOI；spurious 中断不能 EOI。
- 目前只有 BSP 有 per-CPU 初始化；AP 仍由后续切片拉起。
- 没有启用定时器；LVT timer、LINT0/LINT1、APIC error 都保持 masked，
  legacy 8259 PIC 也已在 `idt_init()` 中屏蔽。

## 测试

```bash
make test
```

结果（`SMP=1`，PASS）：

```text
cpu 0: online apic_id=0
trap: breakpoint cpu=0 vector=3 rip=0x2006d5
TEST PASS: interrupts
TEST PASS: per-cpu
TEST PASS: ipi
TEST PASS: idle
TEST PASS: boot-serial
RESULT: PASS
```

selftest 的自 IPI 做法：保持 IF=0 发送 fixed IPI → 执行 `sti; hlt` → 该 IPI
必须唤醒 CPU、进入 handler、EOI 并返回；随后等待 `ipi_count` 增加。这同时
验证了 LAPIC 发送、IDT 向量、trap frame 返回和 idle 原语。正常启动路径另测：

```bash
timeout 3s make run
# 输出 "idle: no selftest requested; entering idle loop" 后停在 idle，命令 124 超时
```

原始日志：`docs/logs/phase1a-3-lapic-smp1.log`。

## 下一步

AP trampoline、INIT/SIPI、每核栈、GS/per-CPU 初始化、等待全部 AP online，
以及 BSP→AP 的 IPI 计数测试。
