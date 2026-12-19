# 阶段 1a-1：BSP 到 C、串口与测试基线

- 日期：2026-12-15
- 分支：`main`
- tag：`phase1a-1-boot-serial`

## 范围

本切片只做一件事：**BSP 从 QEMU Multiboot1 启动到 C 环境，并用串口输出
一个可自动判定的 PASS**。同时建立最小构建、运行、超时测试和日志设施。

明确不做：IDT/异常、LAPIC、AP 启动、timer、task、调度器、锁、等待队列。
GDT、页表和 BSS 清零属于进入 C 的必要条件，因此包含在本切片。

## 实现

- `arch/x86_64/boot.S`
  - Multiboot1 header（bit1 请求内存信息，bit16 给出物理地址字段）；
  - 32 位入口：保存 EAX/EBX，加载 flat GDT，设置启动栈，开启 PAE；
  - 恒等页表：PML4[0] → PDPT[0] → PD0（0..1 GiB，2 MiB WB 页），
    PDPT[3] → PD3 的 502/503 项（IOAPIC/LAPIC 的 uncached 2 MiB 窗口）；
  - 设置 `EFER.LME`，打开 CR0.PG，远跳进入 64 位；重装 64 位 GDTR；
  - 清零 BSS，重新设置栈，以 `(magic, info_phys)` 调用 `kernel_main()`。
- `arch/x86_64/link.ld`
  - 物理/虚拟基址 `0x00200000`，`.text.boot` 排在最前；
  - 导出 `_skernel/_edata/_ebss`，供 Multiboot header 使用。
- `arch/x86_64/platform.c`：`platform_exit()`（QEMU isa-debug-exit）与
  `platform_halt()`。
- `driver/serial.c`：COM1 初始化与阻塞发送。
- `kernel/console.c`：最小 `console_printf`（`%% %c %s %d %u %x %p`，支持
  `l/ll/z` 长度修饰符，不支持 width/precision）。
- `kernel/panic.c`：打印 `PANIC: ...` 后以失败状态退出。
- `kernel/main.c`：检查 Multiboot magic、内存信息、cmdline；当 cmdline 含
  `selftest=boot-serial` 时打印 PASS 并退出，否则停机。
- `tests/qemu_harness.py`：启动 QEMU、抓串口日志、强制超时，按退出码和
  串口标记判定 PASS/FAIL。
- `Makefile`：`run` / `test` / `test-matrix` / `clean`；`SMP` 可覆盖；
  头文件依赖通过 `-MMD -MP` + `-include` 跟踪。

## 契约与不变量

- 进入 `kernel_main()` 时：恒等映射已开启，`IF=0`，`DF=0`，BSS 已清零，
  栈 16 字节对齐，Multiboot magic 在第一个参数，info 物理指针在第二个参数。
- 第一次进入 C 之前，所有手写汇编都在 `arch/x86_64/boot.S`；通用 C 文件不写
  inline asm。端口 I/O 和 `cli; hlt` 各自封装在 `include/arch/x86_64/io.h`
  与 `arch/x86_64/platform.c`。
- 编译关闭 red zone、SSE/MMX/x87；本阶段不保存 FPU/SIMD 状态。
- selftest 由 cmdline 触发，不使用 `#ifdef TEST` 改变核心路径。PASS 行只在
  magic、内存信息、cmdline 三项检查通过后打印。
- `panic()` 和 `platform_exit()` 永不返回；QEMU 退出码规则：写值 0 → 退出码
  1（PASS），写值 1 → 退出码 3（FAIL）。
- BSS 清零范围严格为 `[__bss_start, __bss_end)`，不能越界：QEMU 的 Multiboot
  loader 会把 cmdline 字符串放在 `bss_end` 之后。

## 测试与结果

构建：

```bash
make
```

构建通过；`readelf`/`nm` 检查到 `_skernel=0x200000`、`_start=0x200020`，
Multiboot header 在 raw binary 偏移 0，`_edata=0x207000`、`_ebss=0x20b000`，
未定义符号为空，链接无警告。

验收（`make test-matrix`，SMP=1/2/4 全部 PASS，退出码 0）：

```text
=== boot selftest: SMP=1 ===
[task-lab] x86_64 BSP: entered C
boot: BSP reached C (magic=0x2badb002 info=0x9500 flags=0x24f)
boot: mem lower=639 KiB upper=260988 KiB
boot: cmdline "/home/ajax/Desktop/Project/Kernel/task-lab/build/kernel.bin selftest=boot-serial"
TEST PASS: boot-serial

RESULT: PASS
```

SMP=2、SMP=4 输出形式相同，均 PASS。原始串口日志：
`docs/logs/phase1a-1-smp1.log`、`docs/logs/phase1a-1-smp2.log`、`docs/logs/phase1a-1-smp4.log`。

交互运行 smoke test：

```bash
timeout 3s make run     # 预期输出启动信息后停在 cli; hlt，命令以 124 超时退出
```

输出包含 `idle: no selftest requested; halting`，说明不带 selftest 时走停机
路径，没有误退出。

负向检查（验证 harness 不会把“缺输出”当通过）：

```bash
python3 tests/qemu_harness.py \
  --qemu qemu-system-x86_64 \
  --kernel build/kernel.bin \
  --smp 1 --timeout 10 \
  --append "selftest=boot-serial" \
  --log build/test-negative-marker.log \
  --expect "TEST PASS: definitely-not-present"
# 结果：退出码 1，RESULT: FAIL（missing expected line）；内核本身仍打印真实 PASS
```

## 失败与修复

**失败现象**：第一次运行 selftest 时内核启动成功，但 cmdline 为空，因此没有
进入 selftest，harness 等 10 秒超时判 FAIL。

**定位**：临时打印 Multiboot info 中的 `cmdline` 指针和内容，得到
`cmdline ptr=0x20b000`，内容全 0。`0x20b000` 正好是 `__bss_end`。
QEMU 的 Multiboot loader 会把自动生成的 cmdline 字符串放在内核 `bss_end`
之后；该地址的字符串被清掉了。

**根因**：BSS 清零代码：

```asm
lea __bss_start(%rip), %rdi
lea __bss_end(%rip), %rcx
subq %rdi, %rcx
xorl %eax, %eax
rep stosq
```

`rep stosq` 的计数单位是 **qword**，但 `rcx` 里是**字节数**，导致清零范围是
预期长度的 8 倍（`0x207000..0x227000`），覆盖了 `0x20b000` 的 cmdline 以及
BSS 之后的部分物理内存。

**修复**：在 `rep stosq` 前加 `shrq $3, %rcx`。

**回归保护**：`boot-serial` selftest 依赖 QEMU 放在 `bss_end` 之后的 cmdline；
如果 BSS 清零再次越界，cmdline 消失，selftest 会失败。该 selftest 同时也是
本切片对“BSS 精确清零”的回归测试。

**教训**：QEMU Multiboot1 的 `bss_end` 之后不是可随意覆盖的空闲内存；后续
设计内存分配时要显式避让 bootinfo 和 cmdline。

## 待观察 / 风险

- 还没有 IDT；任何异常都会 triple fault，当前只能靠 QEMU 退出/超时判定失败。
- 0..1 GiB 的 2 MiB 映射包含未使用的 MMIO 空洞（暂未访问）；加入设备驱动时
  需要重新处理映射属性。
- 启动栈没有 canary；阶段 2 引入任务栈时一起加。
- 目前没有内存分配器；Multiboot info/cmdline 指向的是物理内存，后续复用
  这段内存前需要先复制到内核自有区域。
- 只用 BSP 做了验证；SMP 参数虽然开了多个 vCPU，但 AP 还没被启动。

## 下一步（待用户审查后）

1. 加入 GDT/TSS 的可扩展布局（为 per-CPU TSS 和后代 per-CPU 状态留位）。
2. IDT + 基本异常入口（trap frame），先验证缺页/除零等异常能打印现场。
3. LAPIC 初始化与 IPI 收发。
4. AP trampoline + INIT-SIPI + 每核栈 + per-CPU GS，再进入每核 idle。
5. 之后才进入阶段 2，由用户自己实现 switch。
