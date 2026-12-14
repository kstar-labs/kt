# ADR 0001: 启动方式、内存模型与测试退出

- 日期：2026-12-15
- 状态：接受
- 范围：阶段 1a 第一个切片

## 背景

阶段 1 需要一个能长期演进的教学内核底座。它只跑 QEMU/KVM、只有内核线程，
未来阶段 2 要加手写上下文切换、阶段 1a 后段要加 AP trampoline 和 LAPIC。
底座的选择应该减少无关复杂度，同时保留后续扩展空间。

## 决策

1. **启动协议用 Multiboot1，QEMU `-kernel` 直接加载 raw binary。**
   使用 header 的 bit16 地址字段，链接与加载物理地址 `0x00200000`。
2. **内核恒等映射，不做高半区。**
   0..1 GiB 用 2 MiB 页映射为 WB；IOAPIC/LAPIC 两个 2 MiB 窗口用 2 MiB 页
   映射为 uncached（PWT+PCD）。当前 QEMU 内存为 256 MiB。
3. **C 运行环境：** flat GDT，`IF=0`，`DF=0`，BSS 已清零，16 KiB 静态启动栈；
   编译关闭 red zone、SSE/MMX/x87，使用 `-nostdinc` 和自有的最小类型定义。
4. **测试退出使用 QEMU `isa-debug-exit`。**
   `platform_exit(PLATFORM_EXIT_PASS)` 写值 0，QEMU 退出码为 1；
   `platform_exit(PLATFORM_EXIT_FAIL)` 和 `panic()` 写值 1，QEMU 退出码为 3。
   这是一个显式测试设施，不是通用关机接口。
5. **第一个切片不引入 IDT/LAPIC/AP/task/scheduler。**
   下一批再单独加入异常入口和 AP 启动。

## 原因

- 恒等映射让物理地址、虚拟地址和链接地址相同，简化 32 位到 64 位过渡以及
  后续 AP trampoline 中的低地址代码。本项目没有每任务地址空间，高半区
  在这个阶段只会增加地址换算。
- Multiboot1 是 QEMU `-kernel` 与 Avatar 都验证过的路径，header 和加载流程
  简单，不需要引入 GRUB 或其它 bootloader。
- 用 2 MiB 页而不是 1 GiB 页，避免依赖 CPU 的 1 GiB 页能力。
- QEMU debug-exit 让测试有确定的退出码；仅靠串口或超时会把“挂死”和“成功”
  混在一起。
- 关闭 FPU/SIMD 和 red zone 能让阶段 2 的上下文切换只保存 callee-saved
  寄存器和 SP，先不引入额外状态。

## 后果

- 以后加入用户态、独立页表或需要 >1 GiB 物理内存时，要扩展或重做页表；
  高半区和 NX/WP 也要到那时重新评估。
- 0..1 GiB 的 2 MiB WB 映射覆盖了部分未使用的 MMIO 空洞；在加入这些设备前
  不要访问它们。
- 现在没有 NX/WP，代码和数据页没有执行/写保护。
- `platform_exit()` 依赖 QEMU 设备；换到真机或其它平台时需要新的实现。
- 目前没有 IDT，任何异常都会 triple fault；这是下一个切片要消除的缺口。
- QEMU 会把 Multiboot 生成的 cmdline 字符串放在内核 `bss_end` 之后，
  因此内核不能写越界到 BSS 之后的内存。见阶段日志中 `rep stosq` 计数
  单位造成的实际失败。
