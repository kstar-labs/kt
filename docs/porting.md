# 架构无关运行时：porting contract

本文件记录 `kt` 的发布边界、宿主服务、port API 和集成顺序。最终运行时源码由
`include/kt/` 与 `kernel/` 两个目录组成，并依赖共享的 `ktypes` 头；
`docs/porting_template.md` 提供最小实现模板。

## 目录边界

可移植运行时源码：

```text
kernel/task.c
kernel/task_ext.c
kernel/kernel_cpu.c
kernel/sched/*.c
kernel/locking/*.c
kernel/time/time.c
kernel/time/timer.c
kernel/time/hrtimer.c
kernel/time/time_internal.h
```

公共头全部位于 `include/kt/`：

```text
include/kt/kt.h             聚合入口
include/kt/config.h         编译期配置
include/kt/version.h        版本号
include/kt/host.h           宿主服务接口
include/kt/cpu_port.h       可选内置 CPU 局部 port（IRQ/relax）
include/kt/kernel_port.h    调度器 port
include/kt/time_port.h      时间/定时器 port
include/kt/task.h           任务生命周期与任务存储池
include/kt/task_ext.h       执行域扩展
include/kt/sched*.h         调度器、调度类与优先级
include/kt/{mutex,rt_mutex,waitqueue,spinlock,preempt}.h
include/kt/{time,timer,hrtimer,time_port}.h
```

`kernel/time/` 下的 `time_internal.h` 以及 `kernel/sched/sched_internal.h` 是
私有实现头，不属于公共 API。`arch/`、`port/`、`driver/`、`include/cpu.h`、
`include/panic.h`、`include/latency.h`、`include/console.h` 属于宿主或参考实现，
不随运行时核心发布。

发布检查：

```sh
make check-core-portability
make check-release
make release-lib
make check-link
make single-header
make check-single-header
```

- `check-core-portability` 扫描 `kernel/` 和模块公共头，禁止直接依赖架构、trap、
  LAPIC 或宿主 panic/console/latency 头。
- `check-release` 把 `include/kt/` 暂存为 include 根目录，并配合 `ktypes` 的
  include 目录编译所有 `kernel/**/*.c` 和公共头；日志/延迟观测关闭，验证最小
  宿主依赖。
- `release-lib` 用 `-c` 把上述源码编译为 `build/release/obj/` 下的对象文件，
  再用 `ar` 打包为 `build/release/libkt.a`，同时保留
  `build/release/include/kt/` 和 `build/release/manifest.txt`。默认使用最小
  host 配置（当前 `SMP`、关闭日志/延迟），可通过 `KT_RELEASE_DEFINES` 覆盖。
- `check-link` 编译 `tests/minimal_host_stub.c` 与 `tests/link_entry.c`，用
  `-nostdlib` 和 `--whole-archive` 链接静态库，验证每个模块对象都被链接且所有
  必须的 port/host 符号都能被一个最小宿主 stub 满足。该 stub 只用于链接检查，
  不是可启动的调度器宿主。
- `single-header` 调用 `tools/amalgamate.py`，把公共头、私有头和核心源码合并成
  `build/single-header/kt.h`，并保留对 `ktypes.h` 的 include。单头仍以
  `include/kt + kernel` 为源码，使用 `KT_IMPLEMENTATION` 在恰好一个 TU 中实例化。
- `check-single-header` 编译一个实现 TU、一个重复包含两次的声明 TU、最小 host
  stub，并在 `-nostdlib` 下链接；同时检查最小配置、开启日志/延迟/多 CPU 的配置，
  以及内置 CPU port 配置。细节见 [docs/single-header.md](single-header.md)。

## 编译期配置

`include/kt/config.h` 给出默认值；宿主可在包含任何 kt 头之前用 `-D` 或生成配置头
覆盖：

| 宏 | 默认 | 含义 |
|---|---:|---|
| `KT_CONFIG_SMP_CPUS` | 1 | 参与的 CPU 数，必须不超过 `KT_CONFIG_MAX_CPUS` |
| `KT_CONFIG_MAX_CPUS` | 8 | 每 CPU 数组的编译期上限；`KT_MAX_CPUS` 是其兼容别名 |
| `KT_CONFIG_MAX_TASKS` | 16 | 普通任务池槽位数（boot/AP idle 不占用） |
| `KT_CONFIG_TASK_STACK_SIZE` | 16384 | 普通任务内核栈字节数，必须为 16 的倍数 |
| `KT_CONFIG_ENABLE_LOG` | 1 | 为 0 时不要求宿主实现 `kt_host_log()` |
| `KT_CONFIG_ENABLE_LATENCY` | 1 | 为 0 时不要求实现 `kt_host_latency_*()` |
| `KT_CONFIG_ENABLE_BUILTIN_CPU_PORT` | 0 | 为 1 时使用 x86_64/AArch64/RISC-V64 内置的本地 IRQ/relax 实现 |

默认配置是单 CPU、静态任务池、开启日志和延迟观测的学习配置。想要最小依赖的
宿主可以关闭日志/延迟选项；`kt_host_panic()` 和未内置的 port 函数仍然必需。

## 宿主服务

核心通过 `include/kt/host.h` 访问宿主服务，不再直接包含宿主的全局头文件。

必需：

```c
KT_NORETURN void kt_host_panic(const char *fmt, ...);
```

`KT_CONFIG_ENABLE_LOG` 打开时：

```c
void kt_host_log(const char *fmt, ...);
```

`KT_CONFIG_ENABLE_LATENCY` 打开时：

```c
void kt_host_latency_mark_wake(struct kt_task *task);
void kt_host_latency_mark_run(struct kt_task *task, uint64_t now_ns);
void kt_host_latency_switch(void);
void kt_host_latency_tick(uint64_t now_ns);
void kt_host_latency_timer_irq(uint64_t latency_ns);
```

宿主可以用自己的 console/panic/延迟统计实现这些函数；参考 x86_64 宿主的实现
位于 `lib/panic.c`、`driver/console.c` 和 `driver/latency.c`。`make check-link`
使用的 `tests/minimal_host_stub.c` 是一个仅满足链接依赖的最小 stub，不能作为
可运行宿主。

## CPU 局部原语（可选内置）

`include/kt/cpu_port.h` 声明以下六个函数（本地 IRQ 开关和自旋提示）：

- `kt_port_irq_save` / `kt_port_irq_restore`
- `kt_port_irq_enable` / `kt_port_irq_enabled` / `kt_port_irq_flags_enabled`
- `kt_port_cpu_relax`

默认 `KT_CONFIG_ENABLE_BUILTIN_CPU_PORT=0`，由宿主实现这些外部 port 函数。设为 1 时，
x86_64/AArch64/RISC-V64 使用 kt 内置的 inline 实现；自定义 IRQ 模型（如 GIC
priority masking、IRQ tracing）应保持 0 并提供自己的实现。RISC-V 还必须显式定义
`KT_CONFIG_RISCV_SMODE` 或 `KT_CONFIG_RISCV_MMODE` 之一；内核态和特权级假设见头文件注释。

## Port API

调度器 port（`include/kt/kernel_port.h`）：

| 接口 | 语义 |
|---|---|
| `kt_port_this_cpu` | 返回当前 CPU 的 `struct kt_cpu *`；须在任何调度器使用前完成每 CPU 存储绑定。 |
| `kt_port_in_irq_context` | 当前是否处于异常/中断分发上下文；须可从调度器关中断路径安全调用。 |
| `kt_port_context_switch` | 保存 `prev` 的机器上下文并恢复 `next`；调用时本地中断已关闭。 |
| `kt_port_task_init_context` | 为新任务构造初始机器上下文；第一次切换到该任务时必须进入 `kt_task_bootstrap(task)`。 |
| `kt_port_send_resched_ipi` | 向逻辑 CPU `cpu_index` 发送 reschedule IPI；目标 CPU 的处理必须让模块观察到 `need_resched`。 |
| `kt_port_boot_stack_bounds` | 返回 BSP 启动任务使用的栈低/高地址。 |

时间 port（`include/kt/time_port.h`）：

| 接口 | 语义 |
|---|---|
| `kt_port_time_init_bsp` | BSP 探测/标定高精度计数器并设置时钟源。 |
| `kt_port_time_highres_available` | 高精度计数器是否可用。 |
| `kt_port_time_now_counter` / `kt_port_time_counter_frequency` | 读取原始计数器和已标定频率。 |
| `kt_port_time_source` | 返回时钟源名称，仅用于诊断。 |
| `kt_port_time_oneshot_supported` | 是否支持 one-shot 定时器能力。 |
| `kt_port_timer_init_bsp` | 仅 BSP 调用一次，按需标定/初始化周期定时器硬件。 |
| `kt_port_timer_start_oneshot` / `kt_port_timer_start_periodic` | 启动当前 CPU 的 one-shot 或周期硬件定时器。 |
| `kt_port_timer_arm_ns` | 把当前 CPU 的 one-shot 定时器编程到绝对纳秒 deadline。 |
| `kt_port_timer_handle_interrupt` | 定时器中断入口：硬件 EOI + 调用时间模块的 tick/hrtimer 逻辑；IF=0，绝不调度。 |

`kt_port_context_switch()` 的上下文格式由 port 定义；参考 x86_64 port 使用
`task.sp` 保存 RSP，并要求 `offsetof(struct kt_task, sp) == 0`。共享调度器只依赖
port 在切换边界上的原子性和状态约束。

## 宿主必须交付的事件

- **CPU 身份**：在设置每 CPU 寻址之前调用 `kt_sched_cpu_bind(cpu_index)`；把
  `kt_port_this_cpu()` 指向返回的 `struct kt_cpu`。CPU 可参与调度时调用
  `kt_sched_cpu_set_online(cpu_index, true)`。
- **时间基线**：BSP 调用 `kt_time_init_bsp()`；每个 CPU 在调度器和 idle 任务就绪后
  调用 `kt_timer_start()`。时间端口的 BSP 初始化必须在启动 AP 前完成。
- **BSP 启动序列**：
  `kt_task_init_boot()` → `kt_sched_init(&kt_task_boot)` →
  `kt_sched_cpu_set_online(0, true)` → `kt_timer_start()` → 创建/入队任务 →
  `kt_sched_schedule()` → 宿主 idle loop。
- **AP 启动序列**：
  `kt_task_init_ap_idle(cpu, low, high)` → `kt_sched_init(idle)` → `kt_timer_start()`
  → `kt_sched_cpu_set_online(cpu, true)` → 宿主 idle loop。
- **定时器中断**：架构 trap 分派器把定时器向量交给
  `kt_port_timer_handle_interrupt()`；时间模块负责 tick 计数、超时、hrtimer 到期和
  `kt_sched_tick_event()`，宿主不再直接调用调度器 tick 记账入口。
- **trap 返回**：用 `kt_preemptible()` 检查抢占条件，用 `kt_sched_need_resched()`
  查询当前 CPU 的请求，必要时调用 `kt_sched_schedule()`。
- **reschedule IPI**：handler 调用 `kt_sched_request_resched()`，返回路径再调度。
- **idle**：调用 `kt_sched_balance_idle()`，需要时调用 `kt_sched_schedule()`。
- **新任务第一次运行**：port 初始上下文进入 `kt_task_bootstrap()`。

## 任务存储与执行域扩展

默认任务存储是模块内的静态数组，容量由 `KT_CONFIG_MAX_TASKS` 和
`KT_CONFIG_TASK_STACK_SIZE` 决定。宿主需要控制内存时，必须在每 CPU 存储已
绑定之后、`kt_task_init_boot()` 之前调用：

```c
struct kt_task_storage storage = {
    .tasks = tasks,
    .kthread_exts = kthread_exts,
    .stacks = stacks,
    .task_count = count,
    .stack_size = stack_size,
};
bool ok = kt_task_storage_configure(&storage);
```

模块不分配、不释放这些数组；调用后 runtime 一直使用它们。`tasks` 按
`struct kt_task` 对齐，`kthread_exts` 按 `struct kt_kthread_ext` 对齐，`stacks`
必须 16 字节对齐，栈大小必须是 16 的倍数。`boot` 任务和 AP idle 任务有独立存储，
不使用这个池。

普通 kernel-thread 任务使用 `kt_task_create_*()`。执行域层可以创建自己的
`struct kt_task_ext`，并通过：

```c
struct kt_task *kt_task_create_with_ext(void (*entry)(void *), void *arg,
                                        const struct kt_task_attr *attr,
                                        struct kt_task_ext *ext,
                                        const char *name);
```

把执行域挂到任务上。模块不会复制或释放 ext 存储；任务被 `kt_task_join()` 回收时，
在任务池锁之外调用 `ext->ops->release()`。用户线程、vCPU 等域应保持调度器与
域状态分离；trap/syscall/VM-exit 分派留在可选扩展层或宿主，不要把用户/guest
状态塞进 `struct kt_task`。

## 已知边界与后续工作

- 任务/栈/ext 默认是静态池；外部存储通过 `kt_task_storage_configure()` 提供，
  但模块仍不提供动态分配器或自动扩容。
- `kt_uthread_ext` / `kt_vcpu_ext` 是执行域骨架；用户态 trap/syscall、vCPU
  VM-exit、地址空间、FPU/SIMD 上下文和 process/VM owner 对象尚未实现。
- `kt_sched_class` 接口目前是核心内扩展点；公共调度类注册/选择机制尚未提供。
- 物理 CPU 数量由 `KT_CONFIG_SMP_CPUS` 编译期决定；CPU 热插拔和运行时 CPU
  数量管理尚未提供。
- 当前测试通过完整 task-lab x86_64 集成运行；新架构 port 需要自己的 IRQ、
  上下文切换和定时器验收。

历史阶段记录保留在 `docs/stage-logs/` 与 `docs/adr/`，其中的文件路径和旧 API
名称是当时的快照。
