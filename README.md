# task-lab

`kt` 是 k* 内核库生态中的任务运行时：提供任务、调度器、锁、等待队列、时间和
可观测性接口。核心不绑定页表、中断控制器、CPU 启动方式或用户态 ABI，这些由
宿主通过 port 提供。当前版本 **0.2.0**。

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
| 同步 | irqsave spinlock、抢占控制、等待队列、超时、mutex、PI `rt_mutex`、semaphore、completion、sleeping rwlock |
| 时间 | tick、1 kHz 调度 tick、hrtimer、粗粒度回退 |
| 可观测性 | 可选 host latency 钩子；日志/延迟可在编译期关闭 |

核心不直接依赖 x86_64、trap 或 LAPIC 头；独立示例（x86_64 SMP、AArch64 GICv3
SMP）在工作区 `task_lab_demo/` 中，不随核心发布。

## 3. API

公共头在 [include/kt/](include/kt/)，聚合入口是 [include/kt/kt.h](include/kt/kt.h)。
本章按子系统列出常用入口、关键前提和返回值；完整函数签名、字段注释和每个
回调的逐条约束以头文件为准。port 的完整契约和启动时序另见
[docs/porting.md](docs/porting.md) 与 [docs/extensions.md](docs/extensions.md)。

| 子系统 | 主要头文件 |
|---|---|
| 任务与任务句柄 | `kt/task.h` |
| 执行域扩展 | `kt/task_ext.h` |
| 调度器、策略、调度类 | `kt/sched.h`、`kt/sched_prio.h`、`kt/sched_class.h` |
| 锁、抢占、等待队列 | `kt/spinlock.h`、`kt/preempt.h`、`kt/mutex.h`、`kt/rt_mutex.h`、`kt/waitqueue.h`、`kt/sem.h`、`kt/completion.h`、`kt/rwlock.h` |
| 时间、定时器、hrtimer | `kt/time.h`、`kt/time_port.h`、`kt/timer.h`、`kt/hrtimer.h` |
| 端口与宿主服务 | `kt/kernel_port.h`、`kt/cpu_port.h`、`kt/host.h` |
| 辅助设施 | `kt/list.h`、`kt/atomic.h`、`kt/types.h`、`kt/config.h`、`kt/version.h` |

### 3.1 调用约定与初始化顺序

**调用约定：**

- **任务上下文**：会睡眠/阻塞的接口（`kt_wait_queue_wait`、`kt_mutex_lock`、
  `kt_rt_mutex_lock`、`kt_task_sleep_*` 等）只能在普通、非 idle 的 RUNNING
  任务中调用；不能处于 IRQ 上下文，且 `preempt_count == 0`、本地中断使能。
  自行实现阻塞原语时，入口应先调用 `kt_task_assert_can_block()`。
- **IRQ 安全**：`kt_sched_unblock`、`kt_task_unblock`、`kt_wait_queue_signal_*`、
  `kt_sched_request_resched` 等只做记账和唤醒，永不调度，可在 IRQ 上下文调用。
  `kt_sched_schedule` 不得从 IRQ 上下文或 `preempt_count != 0` 的任务中调用。
- **返回值**：句柄 API 在句柄失效（已回收或槽位被复用）时返回 `false`；创建
  接口在任务池耗尽时返回 `NULL`，`kt_task_create_handle` 会把 `*out` 置为无效
  句柄并返回 `false`。空指针、非法权重、非法 RT 策略等编程错误会触发
  `kt_host_panic()`，不是可恢复错误。
- **生命周期**：普通任务和栈默认来自静态池，容量由 `KT_CONFIG_MAX_TASKS` /
  `KT_CONFIG_TASK_STACK_SIZE` 决定；任务入口返回等价于 `kt_task_exit(0)`。
- **句柄**：`struct kt_task_handle` 是“槽位号 + generation”，不是引用计数。
  join 成功后句柄失效；槽位被复用时旧句柄会失配。跨任务生命周期保存的引用
  应使用句柄，裸 `struct kt_task *` 只用于确认仍然活动的短期引用。
- **公开结构体**：`struct kt_task`、`struct kt_cpu` 等对诊断和 port 可见，但
  调度状态、队列链接、状态机字段只能通过 API 修改。宿主私有状态应放在执行域
  扩展或宿主自己的包装对象中。

**BSP 初始化顺序：**

```c
kt_sched_cpu_bind(0);            /* 先建立本 CPU 的运行时对象 */
kt_time_init_bsp();              /* 探测并标定高精度时钟；必须在启动 AP 前完成 */
kt_task_init_boot();             /* 此前可用 kt_task_storage_configure() 换存储 */
kt_sched_init(&kt_task_boot);    /* boot 任务同时作为 CPU0 的 idle/current */
kt_sched_cpu_set_online(0, true);
kt_timer_start();                /* 启动本 CPU 的 tick/one-shot 定时器 */

/* 之后可以创建/入队普通任务 */
```

**AP 初始化顺序：**

```c
kt_sched_cpu_bind(cpu_index);
idle = kt_task_init_ap_idle(cpu_index, stack_low, stack_high);
kt_sched_init(idle);
kt_timer_start();
kt_sched_cpu_set_online(cpu_index, true);
```

**运行期事件：**

- **trap 返回**：在允许抢占时检查 `kt_preemptible()` 与
  `kt_sched_need_resched()`，必要时调用 `kt_sched_schedule()`。
- **reschedule IPI**：处理函数调用 `kt_sched_request_resched()`，返回路径再调度。
- **idle 循环**：调用 `kt_sched_balance_idle()`；返回 `true` 时再调用
  `kt_sched_schedule()`。
- **定时器中断**：由时间/中断 port 调用 `kt_timer_interrupt()`（参考 port 通过
  `kt_port_timer_handle_interrupt()` 完成 EOI 后进入），宿主不要直接调用
  `kt_sched_tick()` 做时间记账。

完整的启动顺序、trap 返回钩子和中断时序见
[docs/porting.md](docs/porting.md)。

### 3.2 任务创建与执行域

**任务状态：**

| 状态 | 含义 |
|---|---|
| `KT_TASK_STATE_NEW` | 空闲槽位或尚未启动的任务 |
| `KT_TASK_STATE_READY` | 可运行，通常在调度类运行队列中 |
| `KT_TASK_STATE_RUNNING` | 当前在某个 CPU 上运行 |
| `KT_TASK_STATE_BLOCKED` | 睡眠中，不在 CPU 上，也不在运行队列中 |
| `KT_TASK_STATE_DEAD` | 已退出、等待 `kt_task_join()` 回收 |

**创建接口：** 所有 `kt_task_create*()` 只初始化任务并把状态设为 READY，
**不会自动入队**；创建后必须调用 `kt_sched_enqueue(task)` 或句柄版
`kt_task_handle_enqueue(handle)`。

| 接口 | 作用 |
|---|---|
| `kt_task_create(entry, arg, name)` | 在当前 CPU 上创建 pinned 普通 fair 任务 |
| `kt_task_create_on(cpu, entry, arg, name)` | 绑定到指定 CPU 的 fair 任务 |
| `kt_task_create_unpinned(entry, arg, name)` | 创建 fair 任务，允许调度器迁移 |
| `kt_task_create_rt(policy, priority, entry, arg, name)` | 在当前 CPU 创建 FIFO/RR RT 任务 |
| `kt_task_create_rt_on(cpu, policy, priority, entry, arg, name)` | 在指定 CPU 创建 RT 任务 |
| `kt_task_create_kthread(entry, arg, attr, name)` | 按 `struct kt_task_attr` 创建 kernel-thread 任务 |
| `kt_task_create_with_ext(entry, arg, attr, ext, name)` | 挂接调用方提供的执行域扩展；`ext` 不能为 NULL |
| `kt_task_create_handle(attr, entry, arg, ext, name, out)` | 创建任务并输出稳定句柄；`ext` 可为 NULL（默认 kernel-thread 扩展），不会自动入队 |
| `kt_task_init_boot()` | 初始化 CPU0 的 boot/idle 描述符 |
| `kt_task_init_ap_idle(cpu, stack_low, stack_high)` | 初始化 AP 的静态 idle 任务；它永远不进入运行队列 |

**调度属性：**

```c
struct kt_task_attr {
    uint32_t cpu;                  /* 初始亲和 CPU */
    bool pinned;                   /* false 只允许 fair/unpinned 任务 */
    enum kt_task_sched_policy policy; /* NORMAL / FIFO / RR */
    uint8_t rt_priority;           /* NORMAL 必须为 0；RT 为 1..99 */
};
```

- `KT_TASK_SCHED_NORMAL` 使用 fair 调度类；`rt_priority` 必须为 0。
- `KT_TASK_SCHED_FIFO` / `KT_TASK_SCHED_RR` 的有效优先级为 1..99，数值越大
  优先级越高；当前 RT 任务必须是 pinned 的。
- `KT_SCHED_RR_QUANTUM_TICKS` 是 RR 的默认时间片（10 个 tick）。
- 非法的策略/优先级会触发 panic；RT 任务的迁移和负载均衡不在当前 API 范围内。

**存储配置：** 需要在 `kt_task_init_boot()` 之前替换默认静态池时：

```c
struct kt_task_storage storage = {
    .tasks = tasks,                 /* task_count 个 struct kt_task */
    .kthread_exts = kthread_exts,   /* task_count 个 struct kt_kthread_ext */
    .stacks = stacks,               /* task_count * stack_size 字节 */
    .task_count = task_count,
    .stack_size = stack_size,       /* 16 的倍数 */
};

if (!kt_task_storage_configure(&storage)) {
    /* 参数非法或存储已经被使用 */
}
```

`tasks` 按 `struct kt_task` 对齐，`kthread_exts` 按 `struct kt_kthread_ext`
对齐，`stacks` 必须 16 字节对齐；模块不分配/释放这些数组，宿主保证它们在
运行时一直有效。boot 和 AP idle 任务不使用这个池。

**执行域扩展：** 调度策略与执行域（kernel thread / user thread / vCPU）是
分离的。普通任务使用 `kt_task_create_kthread()`；需要自定义域时，初始化
`struct kt_task_ext`（`ops` 非 NULL）并通过 `kt_task_create_with_ext()` 挂接。
扩展存储由宿主提供，模块不复制也不释放：

| 回调 | 调用时机 |
|---|---|
| `ext->ops->detach(task)` | `kt_task_exit()` 标记 DEAD 之前；从 owner 列表摘除，不能阻塞或释放 ext |
| `ext->ops->release(ext)` | `kt_task_join()` 完成换出签收后、槽位归还前；不持有任务池锁，用于最终释放 owner 引用/ext 存储 |

`kt_task_ext_init_kthread()` 可把 `struct kt_kthread_ext` 初始化为默认、无回调
的 kernel-thread 扩展。`kt_uthread_ext` / `kt_vcpu_ext` 目前是预留骨架。

### 3.3 任务生命周期与句柄

**退出与回收：**

- `KT_NORETURN void kt_task_exit(int status)`：终止当前普通任务。调用者必须是
  RUNNING、非 idle 任务，且已释放普通 mutex/等待对象；仍持有的 rt_mutex 会被
  上下文检查拒绝。任务先发布退出状态、调用 `ext->ops->detach()`，再以 DEAD
  状态切换离开，等待 `kt_task_join()` 回收。入口返回等价于退出状态 0。
- `bool kt_task_join(struct kt_task *task, int *status)`：等待目标退出并回收其
  槽位；成功时写回退出状态。目标不能是调用者自身或 idle 任务；同一目标只能由
  一个回收者认领。**裸指针在 join 成功后立即失效**，槽位可能被新任务复用。
- `kt_task_exit_ready()`：由调度器在下一个任务签收 DEAD 任务的换出后调用，
  用于置位 `exit.done` 并唤醒回收者；宿主通常不要直接调用。

**句柄 API：**

| 接口 | 说明 |
|---|---|
| `kt_task_handle_from_task(task, out)` | 把调用者当前仍持有的活动任务包成句柄；不是旧指针校验接口 |
| `kt_task_handle_from_current(out)` | 当前任务转句柄；没有 current 任务时返回 false |
| `kt_task_handle_is_valid(handle)` | 槽位存在、generation 匹配且任务仍在普通任务池中 |
| `kt_task_handle_join(handle, status)` | 句柄版 join；成功后句柄失效 |
| `kt_task_handle_enqueue(handle)` | 句柄版 `kt_sched_enqueue` |
| `kt_task_handle_set_affinity(handle, cpu)` | 句柄版亲和性/迁移操作 |
| `kt_task_handle_set_weight(handle, weight)` | 句柄版 fair 权重设置 |
| `kt_task_handle_set_pi_boost(handle, priority)` | 句柄版 PI 提升设置 |
| `kt_task_handle_unblock(handle)` | 句柄版唤醒 |
| `kt_task_handle_check_canary(handle)` | 句柄版栈 canary 检查 |

句柄 API 在句柄失效时返回 `false`，不会作用到槽位复用后的新任务；底层任务操作
仍然要求调用者满足对应 API 的状态/上下文前提。创建接口 `kt_task_create_handle()`
见 3.2 节。

**亲和性、权重与底层切换：**

- `bool kt_task_set_affinity(task, cpu)`：设置具体 CPU 或
  `KT_CPU_AFFINITY_ANY`。READY 且已入队的任务会迁移；BLOCKED 且 off-CPU 的
  任务会更新亲和性并移动活动超时；RUNNING 任务不能迁移到其他 CPU。idle、
  NEW、DEAD、离线或未初始化 CPU、以及切换尚未签收的任务返回 `false`。
- `bool kt_task_set_weight(task, weight)`：仅 fair 任务有效，权重范围为
  `KT_SCHED_WEIGHT_MIN..KT_SCHED_WEIGHT_MAX`（1..1048576，默认 1024）。非法权重
  触发 panic；任务不会因修改权重而重新入队。
- `void kt_task_switch_raw(prev, next)`：调度器使用的底层切换，调用者负责调度
  状态和队列成员关系；本地中断必须关闭。
- `void kt_task_switch(prev, next)`：带状态检查的手工切换（内部自测/教学用途），
  要求 prev 为 RUNNING、next 为 READY、本地中断关闭。
- `bool kt_task_check_canary(task)`：检查 `stack_low` 处的 64 位栈 canary。
- `kt_task_sched_is_rt()`、`kt_task_effective_rt_prio()` 等 inline 查询用于判断
  有效 RT 状态；有效优先级是 `sched.rt_priority` 与 `pi.priority` 的较大值。

### 3.4 调度器

**CPU 与调度器初始化：**

| 接口 | 说明 |
|---|---|
| `kt_sched_cpu_bind(cpu_index)` | 绑定/返回本 CPU 的 `struct kt_cpu *`；要求在宿主的每 CPU 寻址建立前调用，模块维护 self/cpu_index |
| `kt_sched_cpu_set_online(cpu_index, online)` | 标记 CPU 可参与调度 |
| `kt_sched_cpu_is_online(cpu_index)` | 查询 online 状态 |
| `kt_sched_init(idle_task)` | 初始化本 CPU 调度器；idle_task 必须是当前 RUNNING、未入队的任务，同时成为 current 和 idle_task |
| `kt_sched_current()` | 返回当前 CPU 的 current 任务（可能为 NULL） |

**运行队列与唤醒：**

| 接口 | 说明 |
|---|---|
| `kt_sched_enqueue(task)` | 将 READY、未入队、非 idle 任务入队；pinned 任务进入亲和 CPU，unpinned fair 任务选择负载最低的在线 CPU，必要时发送 reschedule IPI |
| `bool kt_sched_unblock(task)` | 唤醒一个 BLOCKED 任务；返回 true 仅表示本次发生了有效唤醒；不调度 |
| `bool kt_sched_wake_locked(cpu, task)` | 已持有目标 CPU `rq_lock` 的唤醒版本 |
| `kt_sched_yield()` | 当前任务重新入队并协作让出；唯一可运行任务时不会切换 |
| `bool kt_sched_balance_idle()` | idle pull：扫描在线 CPU，把可迁移的 fair 任务拉到本 CPU；由 idle 循环调用 |

**事件、tick 与调度入口：**

| 接口 | 说明 |
|---|---|
| `void kt_sched_request_resched()` | 请求本 CPU 重调度；IRQ/IPI 路径可用，只记账不调度 |
| `bool kt_sched_need_resched()` | 查询当前 CPU 是否有待处理重调度请求 |
| `bool kt_sched_tick()` | 在定时器 IRQ 上下文做当前调度类的 tick 记账；返回 true 表示需要重调度；由时间模块调用 |
| `void kt_sched_tick_event()` | 时间模块的 tick 事件：处理到期 tick 超时并调用 `kt_sched_tick()`；永不调度 |
| `void kt_sched_finish_switch()` | 新任务/切换后路径签收前一任务的 `switching_out`，必要时唤醒 DEAD 任务的回收者；必须在关中断下运行 |
| `void kt_sched_schedule()` | 核心调度入口；可在中断开/关时调用，保存/恢复标志，不能从 IRQ 或 `preempt_count != 0` 调用 |

**调度类与策略：**

- 策略：`KT_TASK_SCHED_NORMAL`（fair）、`KT_TASK_SCHED_FIFO`、
  `KT_TASK_SCHED_RR`。
- RT 优先级：`KT_SCHED_RT_PRIO_MIN` = 1，`KT_SCHED_RT_PRIO_MAX` = 99；有效
  优先级由 `max(sched.rt_priority, pi.priority)` 决定。普通任务被 PI 临时提升后
  按有效 RT 任务运行。
- fair 权重：`KT_SCHED_WEIGHT_DEFAULT` = 1024，最小 1，最大 1048576；
  `KT_SCHED_RR_QUANTUM_TICKS` = 10。
- 调度类对象为 `struct kt_sched_class`，回调为
  `enqueue` / `dequeue` / `pick_next` / `tick`，内置
  `kt_sched_class_rt` / `kt_sched_class_fair` / `kt_sched_class_idle`。
  这些回调在持有目标 CPU `rq_lock` 的关中断上下文运行，不能睡眠、阻塞或获取
  其他锁。当前没有公共的运行时调度类注册接口，它是核心内部扩展点。
- `kt_sched_set_pi_boost(task, priority)` 由 PI 锁内部使用/维护：priority 为 0
  清除提升；非 0 时按有效 RT 类重新入队或原地更新。调用者不得持有 `rq_lock`。

### 3.5 阻塞、睡眠与等待队列

**任务层阻塞原语：** 自定义等待条件/锁时应先阅读头文件中的加锁顺序约定。

| 接口 | 说明 |
|---|---|
| `kt_task_assert_can_block(who)` | 检查当前任务/上下文是否允许阻塞；不满足则 panic |
| `kt_task_prepare_block(wait_list, wq, timed, deadline)` | 在条件锁下把当前任务置为 BLOCKED，可选挂入等待队列/超时；调用者随后释放条件锁并调用 `kt_task_block()` |
| `kt_task_block()` | 调度离开当前任务；被唤醒后返回 |
| `bool kt_task_unblock(task)` | 唤醒 BLOCKED 任务；调用者必须先摘除等待节点并更新条件；可在任务/IRQ 上下文调用，永不调度 |
| `kt_task_sleep_ticks(ticks)` | 至少睡眠相对 `ticks` 个 tick；0 立即返回 |
| `kt_task_sleep_until_ns(deadline_ns)` | 睡眠到 `kt_time_now_ns()` 达到绝对纳秒截止时间；one-shot 不可用时回退 tick |
| `kt_task_sleep_tick()` | 时间模块在 tick 事件中处理睡眠队列的内部入口 |

`kt_task_unblock()` 返回 true 表示本次把任务从尚未唤醒变为可运行；已经
READY/RUNNING 或 on-CPU 且已有 `wake_pending` 时返回 false。`kt_task_sleep_ticks()`
要求 `ticks < 2^31`。

**等待队列：**

```c
kt_wait_queue_t wq;
kt_wait_queue_init(&wq);

bool ready = kt_wait_queue_wait(&wq, cond, arg, timeout_ticks);
```

| 接口 | 说明 |
|---|---|
| `kt_wait_queue_init(wq)` | 初始化内嵌 spinlock 和 waiter 链表 |
| `kt_wait_queue_wait(wq, cond, arg, timeout_ticks)` | 在 `wq->lock` 下检查 `cond(arg)`；不满足则插入等待者并阻塞；条件为真返回 true，超时返回 false；`timeout_ticks == 0` 表示无限等待 |
| `kt_wait_queue_update(wq, update, arg)` | 在 `wq->lock` 下修改等待条件但不唤醒；任务/IRQ 上下文可用（前提是 update 本身安全） |
| `kt_wait_queue_signal_one(wq, update, arg)` | 在同一锁临界区内更新条件并唤醒一个等待者；推荐路径 |
| `kt_wait_queue_signal_all(wq, update, arg)` | 更新条件并唤醒全部等待者；推荐路径 |
| `kt_wait_queue_wake_one(wq)` / `wake_all(wq)` | 只移除并唤醒等待者，不触碰条件；用于显式拆步调用者 |

`cond`/`update` 回调在持有 `wq->lock` 时调用，必须短小，不能睡眠、阻塞或再取
其他锁。丢失唤醒的防止规则是：条件检查、等待者入队和 `BLOCKED` 状态在同一把
`wq->lock` 下完成，信号发送方也在同一锁域内更新条件。`timeout_ticks` 在当前实现
中按相对 tick 超时处理（内部换算为绝对 deadline）；非 0 值必须小于 2^31。

### 3.6 自旋锁、抢占与互斥锁

**自旋锁和抢占控制：**

| 接口 | 说明 |
|---|---|
| `kt_spinlock_init(lock)` / `kt_spin_lock(lock)` / `kt_spin_unlock(lock)` | 普通自旋锁；`lock`/`unlock` 同时维护当前任务的 `preempt_count` |
| `kt_spin_lock_irqsave(lock, &flags)` / `kt_spin_unlock_irqrestore(lock, flags)` | 关中断 + 加锁/解锁 + 恢复中断；`flags` 必须保存在调用者局部变量中 |
| `kt_preempt_disable()` / `kt_preempt_enable()` | 修改当前任务 `preempt_count`；归零且本地中断使能时，`enable` 会消费待处理的 `need_resched` |
| `kt_preemptible()` | 当前 CPU 不在 IRQ 上下文且当前任务允许抢占时返回 true |

锁对象内不保存 IRQ 标志，避免一个 CPU 的 unlock 与另一个 CPU 的保存标志配错。

**mutex 与 rt_mutex：**

| 接口 | 说明 |
|---|---|
| `kt_mutex_init(lock)` / `kt_mutex_lock(lock)` / `kt_mutex_unlock(lock)` | 非递归睡眠 mutex；FIFO 等待者；不支持 PI、不支持递归、无乐观自旋 |
| `kt_rt_mutex_init(lock)` / `kt_rt_mutex_lock(lock)` | 支持优先级继承的睡眠 mutex；等待者按优先级排列，所有权直接转移给最高优先级等待者 |
| `kt_rt_mutex_trylock(lock)` | 非阻塞获取；仅在空闲时成功 |
| `kt_rt_mutex_unlock(lock)` | 释放并转移所有权；调用者不是 owner 时返回 false |
| `kt_rt_mutex_task_is_waiting(task)` | 查询任务是否正阻塞在 `kt_rt_mutex_lock()` 中 |

约束：

- 所有睡眠锁都只能在任务上下文使用；IRQ 上下文不能调用 `kt_mutex_lock()`、
  `kt_rt_mutex_lock()`、`kt_wait_queue_wait()` 或 `kt_task_sleep_*()`。
- `kt_rt_mutex` 的所有 PI 状态由全局 PI 锁保护；加锁顺序为
  **rt_mutex 全局 PI 锁 → rq_lock**，调度器不会获取 PI 锁。
- 等待队列/mutex 的条件锁顺序为 **condition-lock → 本地 rq_lock**；不要在持有
  rq_lock 时再获取等待队列/mutex 锁。
- 阻塞在 `kt_rt_mutex_lock()` 中的任务不能被迁移；PI 图、等待链表和所有权
  转移假设它不会跨 CPU 移动。

### 3.7 时间、定时器与 hrtimer

**高精度时间：**

| 接口 | 说明 |
|---|---|
| `kt_time_init_bsp()` | 仅 BSP 调用，探测/标定高精度计数器并设置时钟源；必须在启动 AP 前完成 |
| `kt_time_highres_available()` | 高精度计数器是否可用 |
| `kt_time_now_counter()` / `kt_time_counter_frequency()` | 读取原始计数器/已标定频率 |
| `kt_time_counter_to_ns(counter)` / `kt_time_ns_to_counter(ns)` | 原始计数器与纳秒互转 |
| `kt_time_now_ns()` | 单调纳秒时间；高精度不可用时回退粗粒度 tick；任务/IRQ 上下文可调用，不取锁 |
| `kt_time_source()` | 时钟源名称，仅用于诊断 |
| `kt_time_oneshot_supported()` | 当前硬件是否支持 one-shot 定时器 |

`KT_TIME_NS_PER_SEC` 是每秒纳秒数。时间 port 的底层函数在 3.8 节。

**tick 定时器：**

- `KT_TIMER_TICK_HZ` = 1000，`KT_TIMER_TICK_PERIOD_NS` 为对应周期。
- `kt_timer_ticks_current()` / `kt_timer_ticks_of(cpu_index)` 读取当前/指定 CPU
  的 tick 计数。
- `kt_timer_tick_reached(now, deadline)` 做回绕安全比较；仅在 `now` 与
  `deadline` 距离小于半个 `uint32_t` 域（约 2^31 tick）时有效。
- `kt_timer_start()` 在调度器/idle 就绪后启动本 CPU 定时器；调用时本地中断必须
  已关闭，硬件定时器启动后 IF 仍保持关闭。
- `kt_timer_interrupt()` 是时间模块的定时器 ISR 逻辑，由时间 port 调用；它处理
  tick、到期超时、hrtimer 和下一次定时器编程，永不调度。
- `kt_timer_oneshot_enabled()` 查询本 CPU 是否处于 one-shot 模式。
- `kt_timer_rearm_locked()` 重新计算 `min(next tick, earliest hrtimer)` 并编程
  本 CPU 定时器；要求 IF=0 且持有本地 `rq_lock`。

**hrtimer：**

| 接口 | 说明 |
|---|---|
| `kt_hrtimer_next_deadline_ns_locked(cpu)` | 返回该 CPU 最早的 hrtimer 截止时间（无则 0） |
| `kt_hrtimer_expire_locked(cpu, isr_now_ns)` | 处理到期 hrtimer 并唤醒任务；返回是否有到期项 |
| `kt_hrtimer_cancel_locked(cpu, task)` | 取消任务的活动 hrtimer |
| `kt_hrtimer_start_locked(cpu, task, deadline_ns)` | 为任务设置绝对纳秒截止时间 |
| `kt_hrtimer_queue_empty(cpu)` / `kt_hrtimer_available()` | 查询队列是否为空/是否支持高精度睡眠 |

hrtimer 队列由调度器的每 CPU `rq_lock` 保护，`*_locked` 接口要求调用者已持有
该锁。高精度睡眠任务在阻塞期间不会迁移，直到被唤醒；`kt_task_sleep_until_ns()`
在 one-shot 不可用时回退 tick 睡眠。

### 3.8 端口与宿主服务

**宿主服务（`kt/host.h`）：**

| 接口 | 前提 |
|---|---|
| `kt_host_panic(fmt, ...)` | 始终必需；不返回 |
| `kt_host_log(fmt, ...)` | `KT_CONFIG_ENABLE_LOG=1` 时必需；为 0 时编译为空操作 |
| `kt_host_latency_mark_wake(task)` | `KT_CONFIG_ENABLE_LATENCY=1` 时必需；为 0 时为空操作 |
| `kt_host_latency_mark_run(task, now_ns)` | 同上 |
| `kt_host_latency_switch()` | 同上 |
| `kt_host_latency_tick(now_ns)` | 同上 |
| `kt_host_latency_timer_irq(latency_ns)` | 同上 |

**CPU 局部 port（`kt/cpu_port.h`）：** 默认 `KT_CONFIG_ENABLE_BUILTIN_CPU_PORT=0`
时由宿主实现；设为 1 时使用内置 x86_64/AArch64/RISC-V64 实现。

```c
uint64_t kt_port_irq_save(void);
void kt_port_irq_restore(uint64_t flags);
void kt_port_irq_enable(void);
bool kt_port_irq_enabled(void);
bool kt_port_irq_flags_enabled(uint64_t flags);
void kt_port_cpu_relax(void);
```

使用内置 CPU port 时，RISC-V 必须且只能定义 `KT_CONFIG_RISCV_SMODE` 或
`KT_CONFIG_RISCV_MMODE` 之一；自定义 IRQ 模型（例如 GIC priority masking、IRQ
tracing）应保持内置 port 关闭并提供上述六个函数。

**调度 port（`kt/kernel_port.h`）：**

| 接口 | 语义 |
|---|---|
| `kt_port_this_cpu()` | 返回当前 CPU 的 `struct kt_cpu *`；调度器使用前完成每 CPU 绑定 |
| `kt_port_in_irq_context()` | 当前是否在异常/IRQ 分发上下文；可在调度器关中断路径安全调用 |
| `kt_port_context_switch(prev, next)` | 保存 prev、恢复 next 的机器上下文；调用时本地中断已关闭 |
| `kt_port_task_init_context(task)` | 为新任务构造初始机器上下文；第一次切换到该任务后必须进入核心的 `kt_task_bootstrap(task)` |
| `kt_port_send_resched_ipi(cpu_index)` | 向逻辑 CPU 发送 reschedule IPI，使目标 CPU 观察到 `need_resched` |
| `kt_port_boot_stack_bounds(&low, &high)` | 返回 BSP 启动任务使用的栈边界，仅 `kt_task_init_boot()` 使用 |

`kt_task_bootstrap(task)` 由核心提供，是 port 初始上下文的交接点；架构 port 的
trampoline 应把新任务第一次运行导向它。

**时间 port（`kt/time_port.h`）：**

| 接口 | 语义 |
|---|---|
| `kt_port_time_init_bsp()` | BSP 探测/标定高精度计数器并设置时钟源 |
| `kt_port_time_highres_available()` | 高精度计数器是否可用 |
| `kt_port_time_now_counter()` / `kt_port_time_counter_frequency()` | 原始计数器/已标定频率 |
| `kt_port_time_source()` | 时钟源名称（诊断） |
| `kt_port_time_oneshot_supported()` | 是否支持 one-shot 定时器 |
| `kt_port_timer_init_bsp(tick_hz)` | 仅 BSP 调用一次，按需标定/初始化周期定时器 |
| `kt_port_timer_start_oneshot()` / `kt_port_timer_start_periodic(tick_hz)` | 启动当前 CPU 的 one-shot/周期定时器 |
| `kt_port_timer_arm_ns(deadline_ns)` | 将当前 CPU 的 one-shot 定时器编程到绝对纳秒 deadline |
| `kt_port_timer_handle_interrupt()` | 硬件 EOI 后调用时间模块的 tick/hrtimer 逻辑；IF=0，绝不调度 |

移植时还要提供调度器需要的 trap 返回、IPI 和时钟初始化时机。完整 port 契约、
启动时序、容错边界和 x86_64 参考实现见 [docs/porting.md](docs/porting.md)。

### 3.9 列表、原子、配置与版本

**双向链表（`kt/list.h`）：** 头文件内 `static inline`，不分配内存、不做同步。
`kt_list_t` 是带头尾指针和计数的链表；`kt_list_node_t` 是嵌入对象的节点。

- `kt_list_init()`、`kt_list_node_init()`
- `kt_list_insert_first()`、`kt_list_insert_last()`、`kt_list_insert_before()`
- `kt_list_delete_first()`、`kt_list_delete()`、`kt_list_contains()`
- `kt_list_is_empty()`、`kt_list_count()`、`kt_list_first()`、`kt_list_last()`
- `kt_list_node_pre()`、`kt_list_node_next()`
- `kt_list_node_parent(node, parent_type, node_name)` 用 `offsetof` 从嵌入节点
  反推父对象。

**原子辅助（`kt/atomic.h`）：**

```c
kt_atomic_store_release_u32(ptr, value);
kt_atomic_load_acquire_u32(ptr);
kt_atomic_fetch_add_u32(ptr, value);
kt_atomic_exchange_u32(ptr, value);
```

这些是跨 CPU 发布/读取 32 位字段的最小原子原语；per-CPU 状态不需要原子操作。

**编译期配置（`kt/config.h`）：**

| 宏 | 默认 | 含义 |
|---|---:|---|
| `KT_CONFIG_MAX_CPUS` | 8 | 每 CPU 数组上限；`KT_MAX_CPUS` 是兼容别名 |
| `KT_CONFIG_SMP_CPUS` | 1 | 参与调度的 CPU 数，`1 <= SMP_CPUS <= MAX_CPUS` |
| `KT_CONFIG_MAX_TASKS` | 16 | 普通任务池槽位数（boot/idle 不占） |
| `KT_CONFIG_TASK_STACK_SIZE` | 16384 | 每个普通任务内核栈字节数，必须是 16 的倍数 |
| `KT_CONFIG_ENABLE_LOG` | 1 | 是否要求 `kt_host_log()` |
| `KT_CONFIG_ENABLE_LATENCY` | 1 | 是否要求 `kt_host_latency_*()` |
| `KT_CONFIG_ENABLE_BUILTIN_CPU_PORT` | 0 | 是否使用内置的本地 IRQ/relax 实现 |
| `KT_CONFIG_RISCV_SMODE` / `KT_CONFIG_RISCV_MMODE` | 未定义 | RISC-V 内置 CPU port 必须二选一 |

配置必须在包含任何 kt 头之前通过 `-D` 或配置头定义；默认值适用于单 CPU、
静态任务池的学习配置。

**版本（`kt/version.h`）：**

```c
KT_VERSION_MAJOR
KT_VERSION_MINOR
KT_VERSION_PATCH
KT_VERSION_STRING
```

当前对外 host contract 为 `kt-host-1`（见 [kpackage.toml](kpackage.toml)）。host-op
或 port 接口增删时应同步修改契约号。

### 3.10 信号量、completion 与读写锁

三者都只依赖 kt 现有的任务阻塞和唤醒路径，不新增 host port，也不引入动态分配。
阻塞操作只能在普通任务上下文调用；`kt_sem_up()`、`kt_completion_complete()` 和
`kt_completion_complete_all()` 只做计数和唤醒，可由 IRQ 上下文调用。

| 原语 | 主要接口 | 语义 |
|---|---|---|
| 计数信号量 | `kt_sem_init/down/trydown/down_timeout/up` | `count` 是权威状态；`up()` 增加计数并唤醒一个有效等待者；等待者被唤醒后重新检查计数；不保证 FIFO，超时单位为 tick |
| completion | `kt_completion_init/wait/wait_timeout/try_wait/complete/complete_all/done` | `complete()` 累积完成计数并唤醒一个等待者；`complete_all()` 唤醒全部并保持完成状态直到重新 `init()` |
| sleeping rwlock | `kt_rwlock_init/read_lock/read_unlock/write_lock/write_unlock/read_trylock/write_trylock` | 多 reader 并发、单 writer 独占、writer 优先；不做递归读、读锁升级、写锁降级、PI 或超时 |

锁内部的加锁顺序固定为“原语内部锁 → CPU `rq_lock`”。`kt_rwlock` 是 sleeping
lock，不是 spinlock；等待 writer 时新 reader 会阻塞。三个原语的语义测试分别为：

```sh
make test-completion SMP=4
make test-sem SMP=4
make test-rwlock SMP=4
```

性能对比使用同一 read-only 临界区：

```sh
make test-rwlock-bench SMP=4
```

该测试先用 mutex 作为基线，再用 `kt_rwlock` 运行相同任务数、CPU 数、迭代数和
临界区，并记录 `elapsed_ns` 与比值。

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
make verify-tla               # 运行形式化验证 TLA+ 模型（需要 JRE/tla2tools）
make verify-cbmc              # 运行 semaphore/completion 的 CBMC harness
make test-completion SMP=4    # completion 语义
make test-sem SMP=4           # 信号量语义
make test-rwlock SMP=4        # sleeping rwlock 语义
make test-sync-multi SMP=4    # 多等待者/多计数
make test-sync-irq SMP=4      # 真实 trap 上下文中的 up/complete/try
make test-sync-migration SMP=4 # 阻塞期间迁移与超时
make test-sync-timeout-race SMP=4 # timeout 与 signal 交错计数不变量
make test-rwlock-stress SMP=4 # 多 reader/writer 并发压力
make test-rwlock-bench SMP=4  # mutex 基线 vs rwlock read-only 性能
make test-rwlock-mixed-bench SMP=4 # mutex vs rwlock 混合读写性能
make test-sync-primitives     # 全部同步原语测试（含 IRQ、迁移、压力、混合性能）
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
