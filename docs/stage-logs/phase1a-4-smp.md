# 阶段 1a-4：AP bring-up、每核栈、跨核 IPI 与 idle

- 日期：2026-12-15
- tag：`phase1a-complete`
- 范围：阶段 1a 的剩余部分（AP trampoline、INIT/SIPI、每核 per-CPU、
  BSP→AP IPI、idle 验收）以及对应测试

## 实现

- 构建
  - Makefile 把 `SMP` 编成 `-DCONFIG_SMP_CPUS=$(SMP)`；
  - 构建目录按 SMP 分开：`build/smp<N>/`，避免不同 CPU 数的 `.o` 混用；
  - `MAX_CPUS=8`，`CONFIG_SMP_CPUS` 越界编译期失败。
- AP 栈与启动
  - AP 使用 BSS 里的静态 16 KiB 栈；BSP 继续使用 boot stack；
  - `arch/x86_64/ap_trampoline.S` 复制到 `0x7000`，入口由 SIPI vector 7 启动；
  - trampoline：临时 GDT → 32 位保护模式 → PAE/CR3/EFER.LME/CR0.PG →
    64 位长模式 → 加载 kernel GDT → 从 mailbox 取每核栈和 CPU index →
    `cpu_ap_entry(cpu_index)`；
  - mailbox 在 `0x7F00`：64 位栈顶 + 32 位 CPU index；
  - `arch_ap_prepare()` 清零并复制低地址页；链接脚本断言 trampoline ≤ 4 KiB；
  - BSP 顺序对每个 AP 执行：写 mailbox → INIT → 10 ms → SIPI → 200 us → SIPI；
    AP online 后才启动下一个。当前阶段使用一个 mailbox。
- AP C 入口
  - `cpu_init_local(index)`：设置本核 `self`/`cpu_index`、`IA32_GS_BASE`、做
    GS self-check；
  - 加载共享 IDT，初始化本核 LAPIC，读取本核 APIC ID；
  - 先打印自己的 `cpu <n>: online apic_id=<id>`，再以 release 写 `online=1`；
  - 最后进入 `cpu_idle_loop()`（`sti; hlt`）。
- BSP
  - `smp_start_secondaries()` 等待每个 AP 的 `online` acquire load；
  - 超时 1000 ms，超时即 panic，不做“静默跳过”；
  - 所有 AP online 后打印 `smp: online=N/N`。
- selftest（`kernel/selftest.c`）
  - 检查所有 CPU 的 `online`/`self_ok`，打印 `smp-online` / `per-cpu`；
  - 等 AP 进入 idle（`idle_count >= 1`）；
  - BSP 做一次 INT3 测试；
  - BSP 在 IF=0 下给自己发 fixed IPI，再执行 `sti; hlt`，验证被唤醒且
    `ipi_count` 增加；
  - BSP 逐个向 AP 发 fixed vector `0xF0`，检查每个 AP 的 `ipi_count`；
  - 再等每个 AP 的 `idle_count >= 2`，证明 IPI handler 返回后重新进入 idle；
  - 最后打印每个 CPU 的 IPI 计数和 AP idle 计数，再给出 `ipi` / `idle` PASS。
- 测试基础设施
  - `tests/qemu_harness.py` 增加 `--expect-cpu-lines`：要求 `cpu 0..N-1`
    每个恰好有一行 `cpu <n>: online apic_id=<id>`，且 APIC ID 互不重复；
  - Makefile 的 `make test` 保留原有 marker，并新增 smp/IPI/idle 的期望；
  - 每个 SMP 值有独立的 serial log 路径。
- 代码清理
  - BSP 和 AP 的 long-mode 进入路径都清 CR0.CD/NW，设置 MP/NE；
  - `boot_pml4`、`boot_gdtr64` 导出给 trampoline 做绝对引用；
  - LAPIC 采用固定 `0xFEE00000` 基址并在初始化时校验，避免共享可变全局指针。

## 契约 / 不变量

- AP 启动假设 LAPIC ID 0..N-1 与逻辑 CPU 编号一致；BSP APIC ID 为 0。
  这是 QEMU 默认拓扑的假设，不是通用硬件实现。
- AP 在设置好 GS、IDT、LAPIC 后才打印并发布 `online`；BSP 用 acquire load
  等待，因此看到 online 后读取本核发布的字段是合法的。
- `this_cpu()` 依赖 `struct cpu.self` 在偏移 0，已有 `STATIC_ASSERT`。
- AP 的 `cpu_index`、栈顶来自 mailbox；BSP 在 AP online 前不覆盖 mailbox。
- 启动期间 BSP 使能中断前完成 IDT/LAPIC/GS；AP 在进入 idle 前才
  `sti; hlt`。所有 handler 都不调度、不睡眠。
- 低地址 `0x7000..0x7FFF` 专用于 trampoline/mailbox；AP trampoline 必须
  能放进一个 4 KiB 页，链接期和运行时各检查一次。
- 没有 ACPI MADT、TSS/IST、timer 中断；LVT timer/LINT0/LINT1/error 和
  legacy PIC 均 masked。
- 启动阶段串口输出不并发：BSP 等 AP online 后才继续，AP 在 online 前打印。
  这不是通用 console 锁；加入调度后要重新处理。

## 测试与结果

基础构建：

```bash
make                 # build/smp1/kernel.bin
make test-matrix     # SMP=1,2,4
```

结果：`SMP=1/2/4` 全部 PASS；同一 matrix 连续运行 5 轮，每轮 3/3 PASS。
SMP=4 的串口日志摘要：

```text
cpu 0: online apic_id=0
smp: starting cpu 1
cpu 1: online apic_id=1
smp: starting cpu 2
cpu 2: online apic_id=2
smp: starting cpu 3
cpu 3: online apic_id=3
smp: online=4/4
TEST PASS: smp-online
TEST PASS: per-cpu
trap: breakpoint cpu=0 vector=3 rip=0x200845
TEST PASS: interrupts
ipi: cpu 0 count=1
ipi: cpu 1 count=1
ipi: cpu 2 count=1
ipi: cpu 3 count=1
idle: cpu 1 entries=2
idle: cpu 2 entries=2
idle: cpu 3 entries=2
TEST PASS: ipi
TEST PASS: idle
TEST PASS: boot-serial
RESULT: PASS
```

所有测试的原始串口日志：`docs/logs/phase1a-4-smp{1,2,4}.log`。
AP trampoline 当前大小 230 字节；链接脚本的 `ASSERT(ap_trampoline_end -
ap_trampoline_start <= 4096)` 通过。

正常路径（不带 selftest）检查所有 CPU 真正进入 idle：

```bash
qemu-system-x86_64 ... -smp 4 -qmp unix:/tmp/qmp.sock,server=on,wait=off \
    -kernel build/smp4/kernel.bin
# QMP: human-monitor-command {"command-line":"info registers -a"}
```

结果（证据在 `docs/logs/phase1a-4-idle-smp4-qmp.txt`）：

```text
CPU#0 RIP=0000000000200938 RFL=00000202 HLT=1 CS=0010 CR0=80000033 CR3=0000000000206000
CPU#1 RIP=0000000000200938 RFL=00000202 HLT=1 CS=0010 CR0=80000033 CR3=0000000000206000
CPU#2 RIP=0000000000200938 RFL=00000202 HLT=1 CS=0010 CR0=80000033 CR3=0000000000206000
CPU#3 RIP=0000000000200938 RFL=00000202 HLT=1 CS=0010 CR0=80000033 CR3=0000000000206000
```

`RIP=0x200938` 位于 `cpu_idle_loop`（0x200920..0x200940），RFL 含 IF（0x202），
HLT=1；说明四核都在自己的关键 idle 循环里，而不是停在 SeaBIOS。该检查是
手动验证；自动验收由 selftest 的 `idle_count` + BSP `hlt` 唤醒覆盖。

负向检查：

- 把某个预期 marker 改成不存在的字符串，harness 以退出码 1 判 FAIL；
- 用 `CONFIG_SMP_CPUS=2` 的内核在 `-smp 1` 下启动，BSP 等待 1 秒后 panic：
  `cpu 1 did not come online`，QEMU 以失败状态退出，harness 判 FAIL。
  这验证了 AP 启动超时/失败路径不是静默忽略。

## 失败与修复

本切片最终实现没有出现运行期失败；上述负向场景是有意构造的失败路径。
实现中确认的约束：

- LAPIC base 若不在 `0xFEE00000` 会立即 panic，而不是访问未映射 MMIO；
- trampoline 复制前清零低地址页，且链接期限制其大小；
- AP 启动使用顺序握手，避免两个 AP 共用 mailbox 或串口输出交错。

## 风险 / 待观察

- **没有 ACPI/MP 枚举**：APIC ID 不连续、BSP ID 不为 0 或 CPU hotplug
  目前都不支持；需要失败超时或后续 MADT 解析。
- **低地址保留区**：`0x7000..0x7FFF` 与静态 AP 栈区/内核 BSS 需要被未来
  分配器明确避开。
- **没有 TSS/IST**：坏栈上的异常/double fault、后续 Ring3 都需要额外处理。
- **没有 timer/外部 IRQ**：当前只验证了 fixed IPI；LAPIC timer 和 IOAPIC
  仍是后续阶段。
- **串口无锁**：启动阶段的顺序握手不适用于调度器引入后的任意并发打印。
- **BSP 栈**仍是 boot stack，未纳入 `ap_stacks`；阶段 2 的 per-task 栈会
  重新设计栈所有权。
- **spurious / unexpected vector 路径**只有代码和计数，没有专门的注入测试。

## 下一步

阶段 1a 已按计划完成。接下来进入阶段 2：task 抽象与上下文切换。
按学习约定，**switch、调度器、锁与等待队列的核心实现由用户先写**，
AI 做契约审查、测试生成、代码解释和与 Avatar 的对照。
