# 最小 port 实现模板

这份清单描述一个新架构/新宿主至少需要提供什么。真正的参考实现是
`port/x86_64/` 和仓库外的 x86_64/AArch64 demo；这里给出复制/改写时的骨架。
接口声明以 `include/kt/kernel_port.h`、`include/kt/time_port.h` 和
`include/kt/host.h` 为准。

## 1. 编译配置

```c
/* 可以只在编译命令上传 -D，也可以提供自己的 kt_config_overrides.h。 */
#define KT_CONFIG_SMP_CPUS            1U
#define KT_CONFIG_MAX_CPUS            8U
#define KT_CONFIG_MAX_TASKS           16U
#define KT_CONFIG_TASK_STACK_SIZE     16384U
#define KT_CONFIG_ENABLE_LOG          1
#define KT_CONFIG_ENABLE_LATENCY      1
```

学习型单核宿主可以先保持默认值。若暂时不想实现日志/延迟观测，把后两个宏设为
0，core 就不再要求 `kt_host_log()` / `kt_host_latency_*()`。

## 2. 宿主服务（include/kt/host.h）

```c
#include "kt/host.h"

KT_NORETURN void kt_host_panic(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    my_console_write("\nPANIC: ");
    my_console_vprintf(fmt, ap);
    my_console_write("\n");
    va_end(ap);
    my_platform_halt();
}

#if KT_CONFIG_ENABLE_LOG
void kt_host_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    my_console_vprintf(fmt, ap);
    va_end(ap);
}
#endif

#if KT_CONFIG_ENABLE_LATENCY
/* 可以直接空实现；也可以接到宿主自己的每 CPU 统计。 */
void kt_host_latency_mark_wake(struct kt_task *task) { (void)task; }
void kt_host_latency_mark_run(struct kt_task *task, uint64_t now_ns) { (void)task; (void)now_ns; }
void kt_host_latency_switch(void) { }
void kt_host_latency_tick(uint64_t now_ns) { (void)now_ns; }
void kt_host_latency_timer_irq(uint64_t latency_ns) { (void)latency_ns; }
#endif
```

`va_list` 相关声明来自宿主自己的编译器内建头；模块公共头不强制使用某种 libc。

## 3. CPU 局部 port 与调度器 port（include/kt/cpu_port.h + kernel_port.h）

如果启用 `KT_CONFIG_ENABLE_BUILTIN_CPU_PORT=1`，下面前六个函数可省略（由
`include/kt/cpu_port.h` 提供）；自定义 IRQ 模型保持 0 并自行实现。RISC-V64 需要
选择 `KT_CONFIG_RISCV_SMODE` 或 `KT_CONFIG_RISCV_MMODE`。

```c
uint64_t kt_port_irq_save(void);          /* 保存并屏蔽本地 IRQ */
void kt_port_irq_restore(uint64_t flags);
void kt_port_irq_enable(void);
bool kt_port_irq_enabled(void);
bool kt_port_irq_flags_enabled(uint64_t flags);
void kt_port_cpu_relax(void);

struct kt_cpu *kt_port_this_cpu(void);    /* 当前 CPU 的 kt_cpu 对象 */
bool kt_port_in_irq_context(void);

void kt_port_context_switch(struct kt_task *prev, struct kt_task *next);
void kt_port_task_init_context(struct kt_task *task);
void kt_port_send_resched_ipi(uint32_t cpu_index);
void kt_port_boot_stack_bounds(uintptr_t *low, uintptr_t *high);
```

实现要点：

- `kt_port_irq_save()` 返回的标志必须能交给 `kt_port_irq_restore()`；
  `kt_port_irq_flags_enabled()` 必须判断“保存时本地 IRQ 是否开启”。
- `kt_port_this_cpu()` 必须在第一次 `kt_sched_cpu_bind()` 之后可用。每 CPU
  存储可用 GS/TPIDR/数组索引等；port 只需返回模块的 `struct kt_cpu *`。
- `kt_port_context_switch()` 只负责保存/恢复机器上下文；共享调度器保证调用时
  本地 IRQ 已关闭。最小内核可以只保存 callee-saved 寄存器，但用户态/FPU
  支持后要扩展 port 的上下文内容。
- `kt_port_task_init_context()` 构造的初始上下文第一次运行必须进入
  `kt_task_bootstrap(task)`。模块负责使能中断、调用入口并处理返回/退出。
- `kt_port_in_irq_context()` 必须反映真实异常分发深度；否则在 IRQ 中误调用
  调度器会破坏栈状态。
- `kt_port_send_resched_ipi()` 需覆盖单核自发/多核目标两种场景；目标中断
  处理最终应让目标 CPU 的返回路径看到 `need_resched`。

## 4. 时间 port（include/kt/time_port.h）

```c
void kt_port_time_init_bsp(void);
bool kt_port_time_highres_available(void);
uint64_t kt_port_time_now_counter(void);
uint64_t kt_port_time_counter_frequency(void);
const char *kt_port_time_source(void);
bool kt_port_time_oneshot_supported(void);

void kt_port_timer_init_bsp(uint32_t tick_hz);
void kt_port_timer_start_oneshot(void);
void kt_port_timer_start_periodic(uint32_t tick_hz);
void kt_port_timer_arm_ns(uint64_t deadline_ns);
void kt_port_timer_handle_interrupt(void);
```

只做 tick 的最小学法：

1. 用一个固定频率计数器实现 `now_counter`/frequency；
2. 返回 `highres_available=true`、`oneshot_supported=true`（或回退到周期模式）；
3. 定时器中断里调用 `kt_timer_interrupt()`，并处理硬件 EOI；
4. `kt_timer_start()` 会启动本 CPU 的时间模块状态；硬件定时器中断必须可达。

时间端口和调度器端口可以共用 IRQ 控制器代码，但不要让时间模块看到架构头。

## 5. 启动顺序

```c
/* BSP */
host_install_vectors();
kt_sched_cpu_bind(0);
host_set_percpu();              /* 每 CPU 存储指向返回的 kt_cpu */
host_time_hardware_init();      /* 时钟/定时器探测 */
kt_time_init_bsp();
kt_task_init_boot();
kt_sched_init(&kt_task_boot);
kt_sched_cpu_set_online(0, true);
kt_timer_start();
start_aps();                   /* 宿主自己的 PSCI/LAPIC/... 启动逻辑 */
create_and_schedule_tasks();
host_idle_loop();
```

每个 AP：

```c
kt_sched_cpu_bind(cpu);
set_this_cpu();
init_local_interrupt_controller();
kt_task_init_ap_idle(cpu, stack_low, stack_high);
kt_sched_init(idle);
kt_timer_start();
kt_sched_cpu_set_online(cpu, true);
host_idle_loop();
```

宿主必须在 `kt_sched_init()` 前关闭 IRQ，并在 `kt_timer_start()` 前完成本 CPU
时间端口初始化。AP 栈由宿主提供；BSP 栈通过 `kt_port_boot_stack_bounds()` 提供。

## 6. IRQ 与 trap 返回

- 定时器向量/IRQ 最终调用 `kt_port_timer_handle_interrupt()`。
- reschedule IPI 的 handler 调用 `kt_sched_request_resched()`。
- 异常/IRQ 返回路径调用：

```c
if (kt_preemptible() && kt_sched_need_resched())
    kt_sched_schedule();
```

- idle loop：

```c
if (kt_sched_balance_idle()) {
    kt_sched_schedule();
} else {
    enable_irq_and_wait();
}
```

## 7. 验收清单

- [ ] `make check-release` 在包含 `include/kt`、`kernel` 和 `ktypes.h` 的 include 路径下编译通过
- [ ] `make check-core-portability` 通过
- [ ] `make release-lib` 生成对象文件和 `build/release/libkt.a`
- [ ] `make check-link` 用最小 host stub 链接 `libkt.a` 成功
- [ ] `make check-single-header` 生成的 STB 风格单头可编译并链接
- [ ] 单 CPU 能启动、创建任务、睡眠/唤醒、退出并 join
- [ ] 定时器中断能驱动 tick 和 hrtimer
- [ ] AP 上线后能看到所有 CPU 的 idle/scheduler 状态
- [ ] 跨 CPU reschedule IPI 能让目标任务消费 `need_resched`
- [ ] 外部存储配置（`kt_task_storage_configure`）与 `kt_task_create_with_ext`
      能正常创建/回收任务
- [ ] 关闭 `KT_CONFIG_ENABLE_LOG` / `KT_CONFIG_ENABLE_LATENCY` 后仍能编译和启动

参考实现：

- [x86_64 参考 port](../port/x86_64/)
- 最小链接 host stub：`tests/minimal_host_stub.c` 与 `tests/link_entry.c`
- x86_64/AArch64 SMP demo（`task_lab_demo`，位于仓库外）
