# 架构无关运行时：porting contract

本文件记录把任务/调度/锁核心和时间配套模块做成架构无关模块后的边界。
运行时每 CPU 状态、宿主状态和时间状态已经分开；时间模块通过独立时间端口
访问硬件。公共 API 已经统一到 `include/kt/` 目录、`kt_` 函数/类型前缀和
`KT_` 常量前缀；动态任务内存和 user thread/vCPU 支持仍在后续阶段。

## 目录边界

运行时核心源码：

```text
kernel/task.c
kernel/task_ext.c
kernel/kernel_cpu.c
kernel/sched/*.c
kernel/locking/*.c
```

时间配套模块源码：

```text
time/time.c          时钟换算、初始化、粗粒度回退
time/timer.c         每 CPU tick、虚拟定时器和定时器事件
time/hrtimer.c       每 CPU hrtimer 队列和到期处理
time/time_internal.h 时间模块每 CPU 状态
```

核心依赖的通用头：

```text
include/kt/kernel_cpu.h      调度器每 CPU 状态（模块持有 kt_cpus[]，宿主绑定/初始化）
include/kt/kernel_port.h     架构 port 接口
include/kt/time.h, include/kt/hrtimer.h, include/kt/timer.h,
include/kt/time_port.h
include/kt/task.h, include/kt/sched.h, include/kt/task_ext.h,
include/kt/preempt.h
include/kt/spinlock.h, include/kt/waitqueue.h, include/kt/mutex.h,
include/kt/rt_mutex.h
include/kt/list.h, include/kt/types.h, include/kt/atomic.h
```

核心和时间模块不再包含 `arch/`、`trap.h`、`lapic.h` 或宿主侧的 `cpu.h`，也
不直接调用 `arch_irq_*`、`this_cpu()`、`lapic_send_ipi()`、
`arch_context_switch()` 或 TSC/LAPIC 定时器操作。这些操作统一通过
`kt_port_*` / [include/kt/time_port.h](../include/kt/time_port.h) 接口进入参考 port。

x86_64 参考 port 在 [port/x86_64/kernel_port.c](../port/x86_64/kernel_port.c)
和 [port/x86_64/time_port.c](../port/x86_64/time_port.c)。
[include/cpu.h](../include/cpu.h) 是宿主侧兼容头，负责把 x86_64 每 CPU 寻址、
`this_cpu()`、启动接口以及 task-lab 的 `struct host_cpu` 留给当前宿主代码与
测试使用；它不是核心模块需要包含的头文件。`host_cpu` 保存 APIC ID、IRQ
嵌套深度、trap/IPI/诊断计数和 latency 统计，由
`host_this_cpu()`/`host_cpu_of()` 访问；高精度时钟探测/读取、定时器硬件编程
和定时器中断入口在时间端口。

边界静态检查：

```sh
make check-core-portability
```

该目标由 `make test-review` 自动执行，扫描 `kernel/`、`time/` 和模块公共头，
禁止重新包含 `arch/`/`cpu.h`/`trap.h`/`lapic.h` 或直接调用架构入口。

## 公共命名空间与头文件布局

- 模块公共头统一放在 `include/kt/`；文件名保留原语义（task/sched/time/timer/
  hrtimer/port 等）。
- 导出函数、公共结构体/typedef 和导出全局对象使用 `kt_` 前缀，例如
  `kt_task_create()`、`struct kt_task`、`kt_sched_class`、`kt_time_now_ns()`、
  `kt_port_irq_save()`。
- 常量、枚举值和宏使用 `KT_` 前缀，例如 `KT_TASK_STATE_READY`、
  `KT_SCHED_RT_PRIO_MAX`、`KT_MAX_CPUS`、`KT_TIMER_TICK_HZ`、
  `KT_CONFIG_SMP_CPUS`。
- `include/kt/types.h` 提供标准固定宽度类型、`bool`/`NULL`/`true`/`false`/
  `offsetof` 等通用基础名；这些标准名不作为模块 `kt_` 命名空间的一部分。
  模块自有的属性/工具宏（如 `KT_NORETURN`、`KT_STATIC_ASSERT`、
  `KT_ARRAY_SIZE`）使用 `KT_` 前缀。
- 宿主侧的 `include/cpu.h`、`include/latency.h`、`include/panic.h`、
  `include/trap.h`、`include/lapic.h` 等，以及 `arch/`/`port/` 中的宿主导出，
  保持宿主命名空间；它们不属于可移植模块的公共 API。

## Port API

宿主需要实现 [include/kt/kernel_port.h](../include/kt/kernel_port.h) 中的全部函数：

| 接口 | 语义 |
|---|---|
| `kt_port_irq_save/restore` | 保存并关闭本地中断，或恢复之前保存的标志。返回值的具体含义由 port 定义。 |
| `kt_port_irq_enable/enabled/flags_enabled` | 开启/查询本地中断；`flags_enabled` 检查 `kt_port_irq_save()` 保存的标志。 |
| `kt_port_cpu_relax` | 自旋等待提示；可以是空操作或编译器屏障。 |
| `kt_port_this_cpu` | 返回当前 CPU 的 `struct kt_cpu *`；必须在任何调度器使用前完成每 CPU 存储绑定。 |
| `kt_port_in_irq_context` | 当前是否在异常/中断分发上下文；必须可从调度器关中断路径安全调用。 |
| `kt_port_context_switch` | 保存 `prev` 的机器上下文并恢复 `next`；调用时本地中断已关闭。 |
| `kt_port_task_init_context` | 为新任务构造初始机器上下文；第一次切换到该任务时必须进入 `kt_task_bootstrap(task)`。 |
| `kt_port_send_resched_ipi` | 向逻辑 CPU `cpu_index` 发送 reschedule IPI；目标 CPU 的 IPI 处理必须使模块观察到 `need_resched`。 |
| `kt_port_boot_stack_bounds` | 返回 BSP 启动任务使用的栈低/高地址，供 `kt_task_init_boot()` 初始化。 |

`kt_port_context_switch()` 的上下文格式由 port 定义；参考 x86_64 port 使用
`task.sp` 保存 RSP，并要求 `offsetof(struct kt_task, sp) == 0`。共享调度器只依赖
port 在切换边界上的原子性和状态约束，不包含上下文切换汇编。

时间模块还需要实现 [include/kt/time_port.h](../include/kt/time_port.h)：

| 接口 | 语义 |
|---|---|
| `kt_port_time_init_bsp` | BSP 探测/标定硬件时钟并设置时钟源。 |
| `kt_port_time_highres_available` / `kt_port_time_now_tsc` / `kt_port_time_tsc_frequency` / `kt_port_time_source` | 查询高精度时钟能力、原始计数器、已标定频率和时钟源。 |
| `kt_port_time_tsc_deadline_supported` | 是否支持 TSC-deadline one-shot（时间模块的能力判断，不直接访问硬件）。 |
| `kt_port_timer_init_bsp` | 按需标定周期定时器硬件；仅 BSP 调用一次。 |
| `kt_port_timer_start_oneshot` / `kt_port_timer_start_periodic` | 启动本 CPU 的 one-shot 或周期硬件定时器。 |
| `kt_port_timer_arm_ns` | 把本 CPU 的 one-shot 定时器编程到绝对纳秒 deadline。 |
| `kt_port_timer_handle_interrupt` | 定时器中断入口：执行硬件 EOI 并调用时间模块的 tick/hrtimer 逻辑。 |

## 宿主必须交付的事件

宿主通过下列入口与运行时交互；运行时字段不再由宿主直接写：

- CPU 身份：设置每 CPU 寻址之前调用 `kt_sched_cpu_bind(cpu_index)`；CPU 可参与调度
  时调用 `kt_sched_cpu_set_online(cpu_index, true)`。
- 时间基线：BSP 在 LAPIC 初始化之后调用一次 `kt_time_init_bsp()`；每个 CPU 在进入
  正常调度/中断前调用 `kt_timer_start()`，由时间模块初始化该 CPU 的 tick/hrtimer
  状态并启动硬件定时器。
- BSP：`kt_task_init_boot()` → `kt_sched_init(&kt_task_boot)` → `kt_timer_start()` → idle。
- AP：`kt_task_init_ap_idle(cpu, low, high)` → `kt_sched_init(idle)` → `kt_timer_start()`。
- 定时器中断：架构 trap 分派器把定时器向量交给
  `kt_port_timer_handle_interrupt()`；时间模块负责 tick 计数、tick 超时、hrtimer
  到期和调度侧的 tick 事件（`kt_sched_tick_event()`），宿主不再直接调用调度器
  tick 记账入口。
- trap 返回：用 `kt_preemptible()` 检查抢占条件，用 `kt_sched_need_resched()` 查询
  当前 CPU 的请求，并在需要时调用 `kt_sched_schedule()`。
- reschedule IPI：handler 调用 `kt_sched_request_resched()`，返回路径再调度。
- idle：调用 `kt_sched_balance_idle()`，需要时调用 `kt_sched_schedule()`。
- 新任务第一次运行：port 初始上下文进入 `kt_task_bootstrap()`。

核心还会直接使用这些独立服务：

- 观测：`latency_mark_run()`、`latency_mark_wake()`、`latency_switch()`；
  实现位于宿主侧 `driver/latency.c`。
- 故障：`panic()`。
- 模块在 `kernel/kernel_cpu.c` 中拥有 `kt_cpus[KT_MAX_CPUS]` 数组；宿主在 CPU
  启动时调用 `kt_sched_cpu_bind()` 绑定身份，再让 `kt_port_this_cpu()` 返回对应实例；
  online 状态通过 `kt_sched_cpu_set_online()` 发布。

时间模块在 `time/` 中拥有自己的每 CPU 状态：tick 计数、one-shot 虚拟定时器和
hrtimer 队列；调度器的 `struct kt_cpu` 只保留任务/队列/抢占状态。时间模块和调度器
通过 `kt_sched_tick_event()`、`kt_sched_wake_locked()`、`kt_sched_request_resched()` 等
模块入口协作。

## 已知边界与后续工作

- 运行时 `struct kt_cpu` 只保留调度状态和 `self`/`cpu_index`/`online`/
  `need_resched`；前两者由 `kt_sched_cpu_bind()` 维护，online/need_resched 由
  `kt_sched_cpu_set_online()`/`kt_sched_request_resched()` 维护。`timer_ticks` 和
  `hrtimerq` 已移到时间模块，宿主集成路径不再直接写运行时字段。
- 任务/栈/扩展本阶段继续使用 `task.c` 内的静态池；动态分配后端暂缓，后续再做
  可插拔内存接口。
- 公共符号已经统一使用 `kt_`/`KT_` 命名空间，公共头位于 `include/kt/`；
  后续只需在打包时确定版本和目录安装规则。
- trap/VM-exit 分派钩子、user thread/vCPU owner 对象和地址空间/FPU 状态尚未
  实现；`kt_task_ext` 目前只有 kernel-thread 域有实际行为。
- 当前测试仍通过完整 task-lab x86_64 集成运行；移植新架构时应增加对应 port
  的 IRQ/上下文切换/定时器测试。
