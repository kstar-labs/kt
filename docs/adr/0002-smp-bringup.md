# ADR 0002: 阶段 1a 的 SMP 启动、per-CPU 与 LAPIC

- 日期：2026-12-15
- 状态：接受
- 范围：阶段 1a 的 IDT/LAPIC/per-CPU/AP 启动/idle

## 背景

阶段 1a 需要在不引入 task、调度器、timer 和锁的前提下完成：

- 每个 CPU 有可独立验证的 per-CPU 状态；
- 基本异常入口和 trap frame；
- LAPIC 初始化和 IPI；
- AP trampoline、INIT/SIPI、每核栈、等待所有 AP online；
- 每核 idle。

目标平台只有 QEMU/KVM（q35），因此可以保留明确、可检查的简化假设，
而不把复杂度放到 ACPI/MADT、TSS、动态分配器或定时器子系统上。

## 决策

1. **CPU 数是编译期配置。**
   Makefile 把 `SMP` 传给 `-DCONFIG_SMP_CPUS=$(SMP)`；每个 SMP 值使用独立的
   构建目录 `build/smp<N>/`，避免不同 CPU 数目的对象文件混用。
   阶段 1a 不做 CPU hotplug。
2. **QEMU 默认拓扑假设：LAPIC ID == 逻辑 CPU 编号，且为 `0..N-1`。**
   BSP 自己的 APIC ID 必须为 0；AP 以 `cpu_index` 作为目标 LAPIC ID。
   不解析 ACPI MADT 或 MP table；非默认拓扑不在本阶段保证范围内。
3. **per-CPU 状态通过 GS 基址访问。**
   `IA32_GS_BASE` 指向本核 `struct cpu`，且 `struct cpu.self` 固定在偏移 0；
   `this_cpu()` 用 `mov %gs:0` 取回指针。BSP 在加载 IDT 前安装 GS base，
   AP 在加载 IDT 前安装自己的 GS base；IDT handler 可以安全调用
   `this_cpu()`。`online`/`self_ok` 用 release 存储发布，观察方用 acquire load。
4. **IDT 约定：**
   256 个门全部安装，全部为 DPL0 中断门（selector 0x10，type 0x8E）；
   向量 `0xF0` 是 fixed IPI，`0xFF` 是 LAPIC spurious；`#BP` 返回并计数，
   其它 CPU 异常打印现场后 panic；没有 TSS/IST。
   IPI handler 发送 EOI；spurious handler 不发送 EOI。
5. **LAPIC 只支持 xAPIC（MMIO）模式，base 必须是 `0xFEE00000`。**
   进入 x2APIC 直接 panic；初始化时屏蔽 LVT timer/LINT0/LINT1/error，
   设置 TPR/SVR；legacy 8259 PIC 在 BSP 的 `idt_init()` 中全部屏蔽。
   阶段 1a 只产生 fixed IPI，不启用任何 timer/外部 IRQ。
6. **AP 启动窗口固定在低地址：**
   trampoline 复制到 `0x7000`，mailbox 在 `0x7F00`；trampoline 必须放进
   一个 4 KiB 页，链接脚本用 `ASSERT` 做编译期检查。
   BSP 对每个 AP 顺序执行：写 mailbox → INIT → 10ms → SIPI → 200us → SIPI；
   只有当前 AP online 后才启动下一个，所以一个 mailbox 足够。
7. **每核栈是静态数组。**
   AP 栈位于 BSS；BSP 继续使用 boot stack。没有动态分配器；`0x7000..0x7FFF`
   与 CPU 栈区都必须由未来分配器避让。
8. **PIT 只用于启动延时/超时。**
   `arch_delay_us/ms` 直接轮询 PIT channel 2（port 0x61 bit 5），只在 BSP
   启动路径和验收等待中使用；不是 timer 中断子系统。
9. **启动阶段的串口输出靠顺序握手串行化。**
   BSP 等 AP online 后才启动下一个/继续打印；AP 在 online 前打印自己的行。
   本阶段不引入 console 锁，因为还没有调度器导致的任意并发打印。

## 后果

- 非 QEMU 默认拓扑（APIC ID 不连续、BSP ID 不为 0、CPU hotplug）目前不受支持；
  后续需要 ACPI MADT 枚举和按 APIC ID 映射 CPU 索引。
- 低内存窗口和静态 AP 栈进入永久保留区；后续内存管理必须遵守。
- 没有 timer 中断、抢占和调度；阶段 4 再引入 LAPIC timer 和 trap 返回路径。
- 没有 TSS/IST；Ring3 或坏栈上的 double fault 还需要额外的栈配置。
- GDT/IDT/页表是共享结构；后续每任务地址空间/TSS 要重新审视。
- 单 mailbox 强迫 AP 顺序启动；并行启动需要每 AP mailbox 或按 APIC ID
  索引的启动参数。
- 启动输出目前依赖握手避免交错；一旦加入调度/并发打印，需要正式的 console
  串行化。
- 测试侧：`make test-matrix` 检查 `SMP=1/2/4`，harness 还要求每个 CPU
  打印唯一 APIC ID 的 online 行；AP 缺失、超时或 panic 都会使测试失败。
