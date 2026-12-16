# 架构无关运行时：porting contract

本文件记录把 `kernel/` 中的任务、调度和锁核心做成架构无关运行时后的边界。
核心已经移除对 x86_64 的直接依赖；运行时每 CPU 状态与宿主硬件、异常、timer、
诊断和 latency 状态也已拆开。时间配套模块、动态任务内存和公共命名空间仍在
后续阶段。

## 目录边界

核心源码：

```text
kernel/task.c
kernel/task_ext.c
kernel/kernel_cpu.c
kernel/sched/*.c
kernel/locking/*.c
```

核心依赖的通用头：

```text
include/kernel_cpu.h      调度器每 CPU 状态（模块持有 cpus[]，宿主绑定/初始化）
include/kernel_port.h     架构 port 接口
include/task.h, sched.h, task_ext.h, preempt.h,
include/spinlock.h, waitqueue.h, mutex.h, rt_mutex.h
include/list.h, types.h, atomic.h
```

核心源码不再包含 `arch/`、`trap.h`、`lapic.h` 或宿主侧的 `cpu.h`，也不直接
调用 `arch_irq_*`、`this_cpu()`、`lapic_send_ipi()`、`arch_context_switch()`。
这些操作统一通过 `port_*` 接口进入参考 port。

x86_64 参考 port 在 [port/x86_64/kernel_port.c](../port/x86_64/kernel_port.c)。
[include/cpu.h](../include/cpu.h) 是宿主侧兼容头，负责把 x86_64 每 CPU 寻址、
`this_cpu()`、启动接口以及 task-lab 的 `struct host_cpu` 留给当前宿主代码与
测试使用；它不是调度器核心需要包含的头文件。`host_cpu` 保存 APIC ID、IRQ
嵌套深度、trap/IPI/诊断计数、timer 硬件状态和 latency 统计，由
`host_this_cpu()`/`host_cpu_of()` 访问。

核心边界的静态检查：

```sh
make check-core-portability
```

该目标由 `make test-review` 自动执行，禁止核心文件重新包含
`arch/`/`cpu.h`/`trap.h`/`lapic.h` 或直接调用架构入口。

## Port API

宿主需要实现 [include/kernel_port.h](../include/kernel_port.h) 中的全部函数：

| 接口 | 语义 |
|---|---|
| `port_irq_save/restore` | 保存并关闭本地中断，或恢复之前保存的标志。返回值的具体含义由 port 定义。 |
| `port_irq_enable/enabled/flags_enabled` | 开启/查询本地中断；`flags_enabled` 检查 `port_irq_save()` 保存的标志。 |
| `port_cpu_relax` | 自旋等待提示；可以是空操作或编译器屏障。 |
| `port_this_cpu` | 返回当前 CPU 的 `struct cpu *`；必须在任何调度器使用前完成每 CPU 存储绑定。 |
| `port_in_irq_context` | 当前是否在异常/中断分发上下文；必须可从调度器关中断路径安全调用。 |
| `port_context_switch` | 保存 `prev` 的机器上下文并恢复 `next`；调用时本地中断已关闭。 |
| `port_task_init_context` | 为新任务构造初始机器上下文；第一次切换到该任务时必须进入 `task_bootstrap(task)`。 |
| `port_send_resched_ipi` | 向逻辑 CPU `cpu_index` 发送 reschedule IPI；目标 CPU 的 IPI 处理必须使模块观察到 `need_resched`。 |
| `port_boot_stack_bounds` | 返回 BSP 启动任务使用的栈低/高地址，供 `task_init_boot()` 初始化。 |

`port_context_switch()` 的上下文格式由 port 定义；参考 x86_64 port 使用
`task.sp` 保存 RSP，并要求 `offsetof(struct task, sp) == 0`。共享调度器只依赖
port 在切换边界上的原子性和状态约束，不包含上下文切换汇编。

## 宿主必须交付的事件

宿主通过下列入口与运行时交互；运行时字段不再由宿主直接写：

- CPU 身份：设置每 CPU 寻址之前调用 `sched_cpu_bind(cpu_index)`；CPU 可参与调度
  时调用 `sched_cpu_set_online(cpu_index, true)`。
- BSP：`task_init_boot()` → `sched_init(&task_boot)` → 启动定时器 → idle。
- AP：`task_init_ap_idle(cpu, low, high)` → `sched_init(idle)` → 启动本地定时器。
- 定时器 ISR：通过 `sched_tick_event()` 完成 tick 计数、tick 超时处理和调度类
  记账；高精度模式还要驱动 hrtimer 队列并调整下一次定时器。
- trap 返回：用 `preemptible()` 检查抢占条件，用 `sched_need_resched()` 查询
  当前 CPU 的请求，并在需要时调用 `sched_schedule()`。
- reschedule IPI：handler 调用 `sched_request_resched()`，返回路径再调度。
- idle：调用 `sched_balance_idle()`，需要时调用 `sched_schedule()`。
- 新任务第一次运行：port 初始上下文进入 `task_bootstrap()`。

核心还会直接使用这些独立服务：

- 时间/高精度定时：`time_now_ns()`、`time_highres_available()`、
  `timer_oneshot_enabled()`、`timer_rearm_locked()`、`hrtimer_cancel_locked()`。
- 观测：`latency_mark_run()`、`latency_mark_wake()`、`latency_switch()`。
- 故障：`panic()`。
- 模块在 `kernel/kernel_cpu.c` 中拥有 `cpus[MAX_CPUS]` 数组；宿主在 CPU
  启动时调用 `sched_cpu_bind()` 绑定身份，再让 `port_this_cpu()` 返回对应实例；
  online 状态通过 `sched_cpu_set_online()` 发布。

时间/高精度定时目前仍由 `time/` 配套实现，且其实现直接读取 `struct task` 和
`struct cpu` 的字段。后续已确定方向：把 tick/hrtimer 队列逻辑整理成独立时间
配套模块，硬件时钟读取、one-shot timer 编程和定时器中断仍由 port/宿主提供。

## 已知边界与后续工作

- 运行时 `struct cpu` 保留的 `self`/`cpu_index`/`online`/`need_resched`/
  `timer_ticks` 已由 `sched_cpu_bind()`/`sched_cpu_set_online()`/
  `sched_request_resched()`/`sched_tick_event()` 维护，宿主集成路径不再直接写
  这些字段。剩余工作是把 time/hrtimer 配套逻辑收进独立时间模块，并统一公共
  符号命名空间；任务/栈/ext 暂继续使用静态池。
- 任务/栈/扩展本阶段继续使用 `task.c` 内的静态池；动态分配后端暂缓，后续再做
  可插拔内存接口。
- 模块公共符号暂时仍是 `task_*`/`sched_*` 等历史命名；后续统一使用公共符号
  命名空间（计划 `kt_` 前缀，并整理 `include/kt/` 头文件布局）。
- trap/VM-exit 分派钩子、user thread/vCPU owner 对象和地址空间/FPU 状态尚未
  实现；`task_ext` 目前只有 kernel-thread 域有实际行为。
- 当前测试仍通过完整 task-lab x86_64 集成运行；移植新架构时应增加对应 port
  的 IRQ/上下文切换/定时器测试。
