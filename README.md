# task-lab

`kt` 是 k* 内核库生态中的任务运行时：提供任务、调度器、锁、等待队列、时间和
可观测性接口。核心不绑定页表、中断控制器、CPU 启动方式或用户态 ABI，这些由
宿主通过 port 提供。当前版本 **0.1.0**。

## 1. k* 库与 kpm

k* 是一组面向裸机内核的独立库，公共基础类型来自 `ktypes`：

| 库 | 作用 |
|---|---|
| `ktypes` | 固定宽度整数、地址类型、属性宏和基础工具宏，不依赖 libc |
| `kb` | 早期入口、boot info、debug、AP 启动、关机/复位 |
| `km` | 物理页分配、buddy/slab、页表/vmalloc、页缓存 |
| `kt` | 本仓库；任务、调度器、锁、时间运行时 |
| `ks` | Linux syscall ABI 分发、用户指针检查、host port 边界 |

`kpm` 是 k* 的工作区/包管理器和轻量构建驱动：

- `kpackage.toml` 描述包版本、生成器、artifact、支持范围；
- `kpm.toml` 描述 workspace 和 target；`kpm.lock` 固定源码 commit、版本、产物哈希；
- `kpm sync` 生成并校验 `.kpm/vendor`；`kpm build` 编译；`kpm run` 运行；
- kt 发布 `include/kt.h` 单头；单头仍依赖宿主的 `kt_port_*`、时间 port 和
  `kt_host_panic()` 等实现。

唯一外部依赖是 `ktypes`。单头由 [tools/amalgamate.py](tools/amalgamate.py) 生成，
源码由 `include/kt/` 和 `kernel/` 组成。

## 2. 支持的平台

`kt` 是架构/平台无关的，`kpackage.toml` 声明 `arch = ["any"]`、
`platform = ["any"]`。移植时由宿主提供 port，当前仓库提供：

| 项目 | 说明 |
|---|---|
| 参考宿主 | x86_64 QEMU/KVM；`arch/x86_64/`、`port/x86_64/`、`driver/`、`init/`、`lib/` |
| 可选内置 CPU port | `KT_CONFIG_ENABLE_BUILTIN_CPU_PORT=1` 时支持 x86_64/AArch64/RISC-V64 的本地 IRQ/relax，自定义 IRQ 模型关闭 |
| 任务 | 静态池/外部存储、动态创建、退出/join、generation 句柄、执行域扩展 |
| 调度 | RT FIFO/RR、fair、idle、SMP per-CPU 队列、亲和性、迁移、idle pull |
| 同步 | irqsave spinlock、抢占控制、等待队列、超时、mutex、PI `rt_mutex` |
| 时间 | tick、1 kHz 调度 tick、hrtimer、粗粒度回退 |
| 可观测性 | 可选 host latency 钩子；日志/延迟可在编译期关闭 |

核心不直接依赖 x86_64、trap 或 LAPIC 头；独立示例（x86_64 SMP、AArch64 GICv3
SMP）在工作区 `task_lab_demo/` 中，不随核心发布。

## 3. API

公共头在 [include/kt/](include/kt/)，主入口是 [include/kt/kt.h](include/kt/kt.h)。

| 子系统 | 主要接口 |
|---|---|
| 任务 | `kt_task_create*`、`kt_task_create_handle`、`kt_task_exit`、`kt_task_join`、`kt_task_handle_*` |
| 调度 | `kt_sched_init`、`kt_sched_schedule`、`kt_sched_yield`、`kt_sched_tick`、`kt_sched_cpu_bind`、`kt_sched_cpu_set_online` |
| 锁与阻塞 | `kt_spinlock_init`、`kt_spin_lock*`、`kt_preempt_*`、`kt_mutex_*`、`kt_rt_mutex_*`、`kt_wait_queue_*` |
| 时间 | `kt_time_*`、`kt_timer_*`、`kt_hrtimer_*` |
| 宿主 port | `kt_port_*`（CPU/IRQ/context switch/time）和 `kt_host_panic`/`kt_host_log`/`kt_host_latency_*` |
| 配置/版本 | `include/kt/config.h`、`include/kt/version.h`、`KT_VERSION_*` |

配置在 [include/kt/config.h](include/kt/config.h)，常用项：

```text
KT_CONFIG_MAX_CPUS
KT_CONFIG_SMP_CPUS
KT_CONFIG_MAX_TASKS
KT_CONFIG_TASK_STACK_SIZE
KT_CONFIG_ENABLE_LOG
KT_CONFIG_ENABLE_LATENCY
KT_CONFIG_ENABLE_BUILTIN_CPU_PORT
KT_CONFIG_RISCV_SMODE / KT_CONFIG_RISCV_MMODE
```

宿主必须实现 `include/kt/kernel_port.h`、[include/kt/time_port.h](include/kt/time_port.h)
和 [include/kt/host.h](include/kt/host.h) 中的 port；日志和延迟观测可选。
完整的 port 契约、启动顺序和扩展点见 [docs/porting.md](docs/porting.md)、
[docs/extensions.md](docs/extensions.md)。

## 4. 添加新平台与运行测试

### 添加新宿主/平台

1. 在 `port/<name>/` 和 `arch/<name>/` 增加参考宿主实现（或只提供 port，复用
   已有架构代码）；
2. 实现 `kt_port_*`：当前 CPU、IRQ 保存/恢复、上下文切换、reschedule IPI、
   启动栈、时钟/定时器 port；
3. 实现 `kt_host_panic()`，按需实现 `kt_host_log()` / `kt_host_latency_*()`；
4. 如有新的 CPU 架构，补充 `kt_port_task_init_context()` 和初始栈帧约定；
5. 增加宿主自测和 `tests/` 用例，必要时更新 `Makefile` 的参考宿主目标；
6. 更新 [kpackage.toml](kpackage.toml) 的支持范围（核心默认 `any`）。

### 运行测试

依赖：C 编译器、`make`、Python 3；参考宿主测试需要 QEMU/KVM。

```sh
make check-core-portability   # 检查核心是否直接依赖宿主/架构头
make check-release            # 用 include/kt + kernel + ktypes 编译发布边界
make release-lib              # 生成 build/release/libkt.a
make check-link               # 最小 host stub + 静态库链接检查
make single-header            # 生成 build/single-header/kt.h
make check-single-header      # 编译/链接生成的单头
make test                     # 基本 QEMU 自测
make test-review              # 调度/锁/时间/生命周期审查测试
```

更多文档：

- [docs/introduction.md](docs/introduction.md)：一页简介
- [docs/porting.md](docs/porting.md)：port API 与启动事件
- [docs/porting_template.md](docs/porting_template.md)：最小 port 模板
- [docs/extensions.md](docs/extensions.md)：存储、执行域、用户态/vCPU 扩展
- [docs/single-header.md](docs/single-header.md)：单头约束
- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md)：开发记录与阶段日志
- [docs/TASK_LEARNING_PLAN.md](docs/TASK_LEARNING_PLAN.md)：原始学习计划
- [docs/logs/](docs/logs/)：里程碑原始串口日志

许可证：MIT，见 [LICENSE](LICENSE)。
