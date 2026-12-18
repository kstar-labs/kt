# kt 简介

> **kt 是一个面向裸机内核的可移植 SMP 任务运行时。**

## 是什么

kt 用 freestanding C11 实现内核线程所需的任务、调度、同步和时间机制：

- **任务**：创建、退出、join、静态/外部存储池、执行域扩展、带 generation 的任务句柄；
- **调度**：fair、RT FIFO/RR、idle，SMP 每 CPU 队列、亲和性、迁移、抢占和 IPI；
- **同步**：spinlock、睡眠 mutex、等待队列/超时、带优先级继承的 RT mutex；
- **时间**：tick、one-shot 定时器、hrtimer 和时钟换算；
- **移植边界**：架构 port、板级/宿主服务与调度核心分离。x86_64、AArch64、
  RISC-V64 可选择使用 kt 内置的本地 IRQ/relax 原语。

源码以 `include/kt/` + `kernel/` 组织，基础类型由 `ktypes` 提供；可以直接编译
成静态库，也可以生成 STB 风格的单个 `kt.h` 和一个外部 `ktypes.h` 依赖。单头是
分发方式，不改变“源码模块化”的开发方式。

kt 不是完整操作系统：它不提供启动流程、页表管理、trap/syscall ABI、中断控制器
驱动、文件系统或用户态进程。它也不处理任务上下文切换的机器细节之外的启动/板级
代码——这些仍属于宿主。

任务池槽位会被回收复用。裸 `struct kt_task *` 只适合仍持有活动任务的短期引用；
需要跨 join 保存任务身份时，使用 `kt_task_handle` 及其句柄 API，槽位 generation
会在每次分配时递增，从而拒绝复用槽位上的旧句柄。

## 用户拿它能做什么

- 在自制内核中接入抢占式多任务、SMP 调度、锁、等待队列和高精度睡眠；
- 学习或实验 fair/RT 调度、优先级继承、SMP 竞争和定时器行为；
- 作为 RTOS、unikernel 或嵌入式多核内核的调度/同步核心原型；
- 将内核线程运行时从架构启动代码和驱动代码中拆出来；
- 后续通过 `kt_task_create_with_ext()` 接入用户线程或 vCPU 扩展。

## 适合谁

- 正在从零实现 SMP 内核的个人开发者；
- 操作系统课程、教学实验和内核学习项目的教师与学生；
- 熟悉 C11、裸机、异常/中断、上下文切换和链接脚本的内核开发者；
- 想研究或验证调度器、PI 锁、等待队列、hrtimer 和 SMP 竞态的人；
- 需要可移植任务核心，但不想绑定 Linux/POSIX ABI 的嵌入式系统开发者。

## 暂时不适合谁

- 需要完整 OS、MMU/地址空间、用户态 ABI 或进程模型的用户；
- 需要生产级认证、长期 ABI 稳定性或硬实时 WCET 保证的系统；
- 依赖动态分配任意数量任务、CPU 热插拔或运行时调度类注册的系统；
- 当前即要求完整 user thread/vCPU 的用户——这两类执行域仍以扩展骨架存在。

## 当前形态

- 版本：`0.1.0`；
- 执行域：kernel thread 已实现，user thread/vCPU 仅有结构占位；
- 平台验证：x86_64 KVM 与 AArch64 QEMU 示例，测试覆盖 SMP 1/2/4/8；
- 分发：`include/kt + kernel` + `ktypes`、静态库 `libkt.a`、生成的 `kt.h`；
- 内置 CPU port：默认关闭，可由宿主覆盖；RISC-V64 需显式选择 S/M mode。

进一步阅读：[README](../README.md)、[porting](porting.md)、
[extensions](extensions.md)、[单头发布](single-header.md)。
