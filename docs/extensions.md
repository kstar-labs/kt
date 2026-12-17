# 扩展指南

`kt` 的核心只包含任务、调度、锁和时间机制。下面的扩展点用来接入用户态、vCPU、
CPU 相关功能和额外的数据域，而不把它们的细节塞进调度器。

## 任务存储

默认任务池是静态数组，容量由 `include/kt/config.h` 控制。宿主可以提供自己的
连续数组来管理更多任务或使用自己的内存：

```c
struct kt_task_storage storage = {
    .tasks = my_tasks,
    .kthread_exts = my_kthread_exts,
    .stacks = my_stacks,
    .task_count = MY_TASKS,
    .stack_size = MY_STACK_SIZE,
};
if (!kt_task_storage_configure(&storage)) {
    /* 参数非法，或 runtime 已经初始化 */
}
```

约束：

- 必须在每 CPU 存储已绑定、且 `kt_task_init_boot()` 尚未调用时配置；
- 三个数组由宿主拥有，模块不会分配/释放；
- `tasks`/`kthread_exts` 按各自结构体对齐，`stacks` 16 字节对齐；
- boot 任务和 AP idle 任务不占用这个池；
- 这仍然是固定容量的存储提供者，不是动态分配的替代品。

## 执行域扩展

调度策略（fair/RT/idle）与执行域分离。调度器只使用 `task->ext` 指针和
`kt_task_ext_ops`；`kt_task_create_kthread()` 是默认的 kernel-thread 便捷入口；
其他域通过：

```c
struct kt_task *kt_task_create_with_ext(
    void (*entry)(void *), void *arg,
    const struct kt_task_attr *attr,
    struct kt_task_ext *ext, const char *name);
```

接入。调用方负责：

- 初始化 ext 的 `domain`/`ops`；
- 保持 ext 存储有效直到任务被 `kt_task_join()` 回收；
- 在 `ops->release()` 中完成最终清理（可释放动态 ext 或释放 owner 引用）。

`kt_task_ext_ops` 当前的钩子：

- `detach(task)`：任务退出、还没有变成 DEAD 时调用，用于从 process/VM 列表摘除；
- `release(ext)`：任务被 join 回收时调用，且在任务池锁之外。

当前只有 `kt_task_ext_init_kthread()` 提供了默认初始化。`kt_uthread_ext` 和
`kt_vcpu_ext` 仍是骨架，后续应各自提供创建入口，而不是修改调度器核心。

## 用户态

调度器不关心 trap frame、地址空间或 syscall ABI。建议的层次：

1. 可选的 process/address-space 子系统拥有页表、用户栈和地址空间引用；
2. `kt_uthread_ext` 保存指向 process 和 user context 的引用；
3. trap/syscall 路径在宿主或可选端口层实现，负责保存/恢复用户寄存器；
4. 用户线程是普通的可调度任务：睡眠、唤醒、抢占、退出仍使用 kt 的公开 API；
5. 用户进程的 wait/exit 语义放在 process 层，不要直接把 `kt_task_join()` 当作
   `waitpid()`；
6. FPU/SIMD 状态若需要保存，扩展 port 的上下文切换或使用任务扩展中的显式标志。
   当前核心编译不依赖 FPU/SIMD，也不会自动保存它们。

## vCPU

vCPU 是一个**可调度的执行域**，不是物理 CPU，也不是新的调度类。推荐：

- 每个 vCPU 有一个内核线程/任务（或由 vCPU 子系统管理的任务包装）；
- task 的 `ext` 指向 vCPU 扩展，扩展持有 vcpu/VM 引用；
- guest 状态、VM-exit 原因和世界切换留在 vCPU 子系统；
- 调度器只负责让 vCPU 任务阻塞、唤醒、抢占和运行；
- vCPU 的释放通过 `kt_task_ext_ops::release()` 归还 owner 引用。

## CPU 与架构

“加 CPU”有三层含义，边界不同：

- **新 CPU 架构**：实现 `kernel_port.h` 和 `time_port.h`，参考 `docs/porting.md`；
  `docs/porting_template.md` 给了最小骨架。
- **更多物理 CPU / SMP**：使用 `KT_CONFIG_SMP_CPUS` 和每 CPU 初始化流程；当前
  运行时最多使用 `KT_CONFIG_MAX_CPUS` 个槽位。
- **CPU 热插拔/运行时 CPU 数**：当前还不支持。要实现时需要新增 CPU 生命周期
  API、任务迁移/排空、每 CPU idle/时间状态回收；不要在扩展层直接写 `kt_cpu`
  私有状态。

CPU 热插拔和运行时 CPU 数属于较大的运行时扩展，建议在核心 API 稳定后单独
设计。vCPU 不需要等待该功能。

## 调度类

`include/kt/sched_class.h` 暴露了 `struct kt_sched_class`，但当前可用的调度类列表
在 `kernel/sched/sched.c` 内固定为 RT、fair、idle，任务策略切换也直接选择
RT/fair。如果希望第三方新增调度类，还需要：

- 一个注册/排序机制（或编译期 class 列表配置）；
- 通用的任务策略选择 API；
- 调度类生命周期和测试契约。

在此之前，应把 `sched_class` 视为“核心内扩展点”，不要在未修改核心的情况下
假设外部调度类会被调用。

## 时间与定时器

`kernel/time/` 提供 tick、hrtimer、时间换算和任务睡眠；当前 hrtimer 队列主要面向
任务睡眠，`*_locked` 接口要求调用方持有目标 CPU 的 `rq_lock`。如果用户态/vCPU
需要大量通用事件定时器，建议在现有队列之上增加独立的 timer object/回调层，而
不是把新的定时器语义直接加到任务结构里。

## 不建议放进核心的东西

- 具体进程/线程 ABI、syscall 表、ELF loader；
- VMCS/VM-exit 解码、vGPU/virtio 设备模型；
- 物理 CPU 启动代码和具体中断控制器驱动；
- 地址空间/页表/物理页分配器；
- 宿主 console/panic 的格式化和硬件访问。

这些通过 port、宿主服务、`kt_task_ext` 和独立子系统接入，能让学习型核心保持
小，同时不限制后续扩展。
