# kt — 可嵌入的任务/调度/锁/时间运行时

`kt` 是一个面向裸机内核和教学项目的可移植运行时模块。它不绑定页面表、中断
控制器、CPU 启动方式或用户态 ABI；这些由宿主提供。运行时核心使用
`include/kt/` 下的公共接口，实现位于 `kernel/`，基础类型来自独立的
`ktypes` 包，当前版本为 **0.1.0**。

设计目标：

- **容易学**：默认配置是单 CPU、静态任务池、只依赖最少宿主接口；
- **容易接**：公共头、宿主服务、调度器 port 和时间 port 分开；
- **能扩展**：任务执行域、外部任务存储、可替换运行环境和 CPU/SMP 接口都为
  后续用户态、vCPU、更多 CPU 留出了边界。

## 发布范围

运行时源码由两个目录加一个外部基础类型依赖组成：

```text
include/kt/    公共头（task、sched、locking、time、port、host、config...）
kernel/        核心实现（含 kernel/time/）
ktypes         ../../ktypes/include/ktypes.h（kpm 依赖，非本仓库源码）
```

这两个目录加 `ktypes.h` 构成发布面，不需要仓库的 `arch/`、`port/`、`driver/`
或测试目录。`make check-release` 会用暂存的 `include/kt/` 和 `ktypes` 的头逐个
编译公共头和 `kernel/` 全部源码；可以用 `KTYPES_INCLUDE` 指定 `ktypes.h` 所在
的 include 目录（默认 `../ktypes/include`）。

其余目录属于参考宿主、测试、文档和开发历史，不随核心发布：

```text
arch/           参考 x86_64 启动、异常、LAPIC、上下文切换
port/           参考 port（x86_64）与移植模板
driver/ lib/    参考 console、panic、latency、字符串
tests/          自测与 QEMU harness
tools/          单头生成器等构建工具
docs/           porting、扩展、模板和历史设计记录
```

## 单头发布（可选）

如果需要一个 STB 风格的单文件发布，执行：

```sh
make single-header        # 生成 build/single-header/kt.h
make check-single-header  # 编译/链接生成的单头
```

在且仅在一个翻译单元中定义 `KT_IMPLEMENTATION`，其他翻译单元只做声明包含：

```c
#define KT_IMPLEMENTATION
#include "kt.h"
```

单头依赖 `ktypes.h`（编译时必须能找到它），并仍需要宿主实现 `kt_port_*`、
`kt_port_time_*`、`kt_host_panic()` 以及按配置启用的可选服务；它的源码仍是
`include/kt/` + `kernel/`，`kt.h` 是可重复生成的产物。详细约束见
[docs/single-header.md](docs/single-header.md)。

## 最小接入

1. 把 `include/kt/` 和 `kernel/` 加入工程，并把 `ktypes/include` 加入
   include 搜索路径；若使用 kpm workspace，依赖 `ktypes` 包的 vendor include。
2. 实现 `include/kt/kernel_port.h`、`include/kt/time_port.h` 中的 port。
3. 实现 `include/kt/host.h` 的 `kt_host_panic()`；日志和延迟观测可选。
4. 按宿主架构完成 CPU/异常/定时器初始化，然后按顺序调用运行时初始化。

最小配置只需要：

```c
/* 默认值即可用于单 CPU 学习环境；可按需覆盖 */
#define KT_CONFIG_SMP_CPUS 1U
#define KT_CONFIG_MAX_CPUS 8U
#define KT_CONFIG_MAX_TASKS 16U
#define KT_CONFIG_TASK_STACK_SIZE 16384U
#define KT_CONFIG_ENABLE_LOG 1
#define KT_CONFIG_ENABLE_LATENCY 1
#define KT_CONFIG_ENABLE_BUILTIN_CPU_PORT 0
```

在 x86_64/AArch64/RISC-V64 上，`KT_CONFIG_ENABLE_BUILTIN_CPU_PORT=1` 会让 kt 内置
本地 IRQ 开关和 `kt_port_cpu_relax()`，宿主可省略这六个 port 实现；自定义 IRQ
模型保持 0。RISC-V 还需显式选择 S/M mode。

当 `KT_CONFIG_ENABLE_LOG=0` 时不需要 `kt_host_log()`；当
`KT_CONFIG_ENABLE_LATENCY=0` 时不需要 `kt_host_latency_*()`。`kt_host_panic()` 和其余 port 函数始终是必需的；启用内置
CPU port 时可省去上面六个局部 port 函数。

BSP 的基本顺序：

```c
kt_sched_cpu_bind(0);
/* 设置宿主每 CPU 存储，使 kt_port_this_cpu() 返回该 kt_cpu */
kt_time_init_bsp();
kt_task_init_boot();
kt_sched_init(&kt_task_boot);
kt_sched_cpu_set_online(0, true);
kt_timer_start();
/* 创建/入队任务，然后： */
kt_sched_schedule();
/* 进入宿主 idle loop：kt_sched_balance_idle / kt_sched_schedule */
```

AP 使用 `kt_task_init_ap_idle()`、`kt_sched_init()`、`kt_timer_start()` 和
`kt_sched_cpu_set_online()`。trap 返回路径使用 `kt_preemptible()`、
`kt_sched_need_resched()`、`kt_sched_schedule()`。完整语义和函数表见
[docs/porting.md](docs/porting.md)。

## 已提供的能力

- **任务**：创建、退出、join、静态/外部存储池、执行域扩展、带 generation 的任务句柄；
- **调度器**：RT FIFO/RR、fair 权重/vruntime、idle、SMP 每 CPU 队列、
  亲和性、迁移、idle pull、抢占和 reschedule IPI；
- **同步**：irqsave spinlock、抢占控制、等待队列/超时、睡眠 mutex、
  优先级继承 `rt_mutex`；
- **时间**：硬件计数器/定时器 port、tick、1 kHz 调度 tick、hrtimer 高精度睡眠、
  粗粒度回退；
- **可观测性**：宿主可选的 latency 钩子；关闭后不增加宿主依赖；
- **测试**：宿主集成测试、portability 检查、仅发布目录的编译检查。

## 扩展方式

- **任务存储**：`kt_task_storage_configure()` 允许宿主提供连续的
  task/kthread-ext/stack 数组，模块不负责分配或释放；默认仍使用静态池。
- **执行域**：`kt_task_create_with_ext()` 把调用方的 `kt_task_ext` 挂到任务上；
  用户态和 vCPU 子系统应通过这个入口接入，而不是把状态塞进调度器。
- **任务身份**：`kt_task_create*()` 返回的裸 `struct kt_task *` 只在调用者仍持有
  活动任务时有效。任务池槽位会被 join 后复用；需要跨任务生命周期保存引用时，
  使用 `kt_task_create_handle()`/`kt_task_handle_from_task()` 得到
  `struct kt_task_handle`，后续通过 `kt_task_handle_*()` 操作。槽位每次分配
  递增 generation，旧句柄不会作用到复用槽位的新任务。
- 更详细的边界和建议见 [docs/extensions.md](docs/extensions.md)。

当前 `kt_uthread_ext` / `kt_vcpu_ext` 只是骨架；用户态 trap/syscall、vCPU
VM-exit、地址空间、FPU 上下文以及 CPU 热插拔尚未实现。`kt_sched_class` 目前
是核心内扩展点，外部调度类注册尚未提供。

## 文档

- [docs/introduction.md](docs/introduction.md)：一页简介、定位与适合人群；
- [docs/porting.md](docs/porting.md)：宿主服务、port API、启动事件和发布边界；
- [docs/porting_template.md](docs/porting_template.md)：最小 port 实现模板；
- [docs/extensions.md](docs/extensions.md)：存储、执行域、用户态、vCPU 和 CPU 扩展；
- [docs/single-header.md](docs/single-header.md)：STB 风格单头的生成与约束；
- [DEVELOPMENT.md](DEVELOPMENT.md)：task-lab 阶段的开发记录和学习日志；
- [TASK_LEARNING_PLAN.md](TASK_LEARNING_PLAN.md)：原始学习计划。

## 检查与验证

```sh
make check-core-portability   # 禁止核心直接依赖架构/宿主头
make check-release           # 用 include/kt + kernel + ktypes 编译
make release-lib              # -c 编译对象并打包 build/release/libkt.a
make check-link               # 用最小 host stub 链接静态库
make single-header            # 生成 build/single-header/kt.h
make check-single-header      # 编译/链接生成的单头
make test                    # 基本 QEMU 自测
make test-review             # 更大范围的调度/锁/时间/生命周期审查
```

`make release-lib` 把 `include/kt/` 暂存到 `build/release/include/kt/`，把
`kernel/**/*.c` 编译为 `build/release/obj/` 下的对象文件，再打包成
`build/release/libkt.a`，并写入构建信息 `build/release/manifest.txt`。编译时会
额外使用 `ktypes` 的头；默认是最小 host 配置（当前 `SMP`、关闭日志和延迟观测）；
可通过 `KT_RELEASE_DEFINES` 覆盖：

```sh
make check-link KT_RELEASE_DEFINES='-DKT_CONFIG_SMP_CPUS=4 -DKT_CONFIG_ENABLE_LOG=1 -DKT_CONFIG_ENABLE_LATENCY=1'
```

`make check-link` 使用 [tests/minimal_host_stub.c](tests/minimal_host_stub.c) 和
[tests/link_entry.c](tests/link_entry.c) 构造一个仅用于链接检查的宿主，并用
`-nostdlib`、`--whole-archive` 链接 `libkt.a`，确保每个对象都被拉入且所有必须的
`kt_port_*`/`kt_host_panic()` 引用都能解析。该 stub 不实现可运行的调度器；它只
用于验证链接边界。生成的静态库针对当前构建宿主架构和编译配置，不是通用二进制。

参考宿主实现位于 `port/x86_64/` 和 `arch/x86_64/`；独立示例（x86_64 SMP 与
AArch64 GICv3 SMP）保存在工作区的 `task_lab_demo/`，不随核心发布。

## 许可

MIT，见 [LICENSE](LICENSE)。
