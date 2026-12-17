#ifndef KT_CONFIG_H
#define KT_CONFIG_H

/*
 * kt 的编译期配置。
 *
 * 默认值面向“单 CPU、静态任务池”的学习配置。宿主可以在包含任何 kt 头文件
 * 之前定义这些宏，或者通过编译器的 -D 选项覆盖它们；每个宏都带默认值。
 * 这使发布包不需要修改源码就能调整容量、关闭可选日志/观测。
 */

/* 同时参与调度的最大 CPU 数；KT_MAX_CPUS 是它的兼容别名。 */
#ifndef KT_CONFIG_MAX_CPUS
#define KT_CONFIG_MAX_CPUS 8U
#endif
#define KT_MAX_CPUS KT_CONFIG_MAX_CPUS

/* 实际配置给运行时的 CPU 数，必须满足 1 <= KT_CONFIG_SMP_CPUS <= KT_CONFIG_MAX_CPUS。 */
#ifndef KT_CONFIG_SMP_CPUS
#define KT_CONFIG_SMP_CPUS 1U
#endif

#if KT_CONFIG_MAX_CPUS < 1
#error "KT_CONFIG_MAX_CPUS must be at least 1"
#endif
#if KT_CONFIG_SMP_CPUS < 1 || KT_CONFIG_SMP_CPUS > KT_CONFIG_MAX_CPUS
#error "KT_CONFIG_SMP_CPUS must be between 1 and KT_CONFIG_MAX_CPUS"
#endif

/* 默认普通任务存储池的容量；boot 和每个 CPU 的 idle 任务不占用这些槽位。 */
#ifndef KT_CONFIG_MAX_TASKS
#define KT_CONFIG_MAX_TASKS 16U
#endif
#if KT_CONFIG_MAX_TASKS < 1
#error "KT_CONFIG_MAX_TASKS must be at least 1"
#endif

/* 每个普通任务的静态内核栈大小（字节）；必须是 16 的倍数。 */
#ifndef KT_CONFIG_TASK_STACK_SIZE
#define KT_CONFIG_TASK_STACK_SIZE 16384U
#endif
#if (KT_CONFIG_TASK_STACK_SIZE % 16) != 0
#error "KT_CONFIG_TASK_STACK_SIZE must be a multiple of 16"
#endif

/*
 * 可选宿主服务。关闭日志后，核心不再要求宿主提供 kt_host_log()；
 * 关闭延迟观测后，核心不再要求宿主提供 kt_host_latency_*()。
 * kt_host_panic() 和 port 接口始终是必需的。
 */
#ifndef KT_CONFIG_ENABLE_LOG
#define KT_CONFIG_ENABLE_LOG 1
#endif
#ifndef KT_CONFIG_ENABLE_LATENCY
#define KT_CONFIG_ENABLE_LATENCY 1
#endif

/*
 * 可选内置 CPU 局部 port（本地 IRQ 开关 + cpu_relax），支持 x86_64、
 * AArch64、RISC-V64。默认 0，宿主继续提供这些 kt_port_* 函数；自定义
 * IRQ 模型必须保持 0。RISC-V 还需要显式选择 S/M mode。
 */
#ifndef KT_CONFIG_ENABLE_BUILTIN_CPU_PORT
#define KT_CONFIG_ENABLE_BUILTIN_CPU_PORT 0
#endif

#endif /* KT_CONFIG_H */
