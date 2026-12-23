# CBMC harness

当前有十五个可运行的 bounded harness，均通过 CBMC 5.95.1：

- `sem_harness.c`：semaphore 非阻塞 `trydown`/`up` 路径；
- `completion_harness.c`：completion 非阻塞 `complete`/`complete_all`/`try_wait` 路径；
- `rwlock_harness.c`：rwlock trylock/unlock、waiter 唤醒、writer 直接交接和阻塞获取循环；
- `task_harness.c`：任务 storage 配置、句柄 generation 和 stack canary；
- `task_create_harness.c`：默认单槽任务池的创建、满池拒绝、状态/身份/canary 初始化；
- `task_join_harness.c`：join 回收、扩展 release、slot/generation 维护和重复 join 拒绝；
- `task_block_harness.c`：`kt_task_prepare_block()` 的 wait queue/sleepq 状态；
- `task_exit_harness.c`：退出前 DEAD/status 发布、ext detach 和调度点；
- `scheduler_harness.c`：scheduler 初始化、current、need_resched、tick、kick、
  CPU-pair 锁序、enqueue、unblock 和 idle→ready 的 `kt_sched_schedule()` 状态转换；
- `sched_class_harness.c`：真实 fair/RT/idle class 的 enqueue/pick_next/tick，
  fair 权重与 vruntime、RT 优先级和 RR slice；
- `sched_balance_harness.c`：unpinned placement、idle pull、READY 迁移和 BLOCKED
  tick deadline 重基；
- `spinlock_harness.c`：真实 spinlock 的 lock/unlock、preempt 计数、IRQ save/restore；
- `waitqueue_harness.c`：真实 waitqueue 的 cond 重查、signal one/all、stale node 和阻塞等待；
- `mutex_harness.c`：真实 mutex 的空闲获取、FIFO wake-one 和阻塞获取循环；
- `rt_mutex_harness.c`：真实 rt_mutex 的 trylock/unlock、一级 PI 和二级 H→M→L PI 链。

## 运行

```sh
make verify-cbmc
```

当前配置：

- `--function main`、`--conversion-check`、`--signed-overflow-check`、
  `--pointer-overflow-check`；
- 全部启用 `--unwinding-assertions`；
- 大多数 harness 使用 `--unwind 8`；scheduler 使用 `--unwind 128`，覆盖
  `kt_sched_init()` 的 100 个 RT 优先级循环；
- task/task_create/task_join/task_block/task_exit 和 scheduler 使用
  `--drop-unused-functions`，避免把未调用路径的链接依赖当作 checked code；
  task_create 额外使用 `-DKT_CONFIG_MAX_TASKS=1 -DKT_CONFIG_TASK_STACK_SIZE=16`；
- stubs：
  - `stubs.c`：端口、spinlock、task wait/unblock、CPU/current 的基本 stub；
  - `task_stubs.c`：task 专用 stubs，保留真实的 `kt_task_assert_can_block()`、
    `kt_task_prepare_block()`、`kt_task_unblock()` 和 `kt_task_join()`；
  - `sched_stubs.c`：scheduler 专用 stubs，保留真实的 `kt_sched_current()`。

## 当前结果

```text
sem_harness         : VERIFICATION SUCCESSFUL
completion_harness  : VERIFICATION SUCCESSFUL
rwlock_harness      : VERIFICATION SUCCESSFUL
task_harness        : VERIFICATION SUCCESSFUL
task_create_harness : VERIFICATION SUCCESSFUL
task_join_harness   : VERIFICATION SUCCESSFUL
task_block_harness  : VERIFICATION SUCCESSFUL
task_exit_harness   : VERIFICATION SUCCESSFUL
scheduler_harness   : VERIFICATION SUCCESSFUL
sched_class_harness : VERIFICATION SUCCESSFUL
sched_balance_harness: VERIFICATION SUCCESSFUL
spinlock_harness    : VERIFICATION SUCCESSFUL
waitqueue_harness   : VERIFICATION SUCCESSFUL
mutex_harness       : VERIFICATION SUCCESSFUL
rt_mutex_harness    : VERIFICATION SUCCESSFUL
```

## 覆盖限制

- semaphore/completion 只覆盖无 waiter 的 non-blocking 路径；
- rwlock 的阻塞获取循环用 harness hook 模拟 peer wakeup，不包含真实调度器睡眠/切换；
- task_create harness 使用 `KT_CONFIG_MAX_TASKS=1` 和 16 字节栈，以默认单槽任务池
  控制 CBMC 规模；不覆盖大任务池分配压力；task harness 本身不覆盖 create；
  task_join harness 将 wait queue 等待 stub 为立即返回；
  task_block harness 不调用会真正切换任务的 `kt_task_block()`；task_exit harness 在
  `kt_sched_schedule()` stub 处终止路径，不验证真实上下文切换；
- scheduler harness 的 fair pick_next/enqueue 是 harness stubs；独立的
  sched_class_harness 编译真实 fair/RT/idle class，但不覆盖 context switch；
- sched_balance_harness 关闭 `--conversion-check`：`kt_timer_tick_reached()` 使用
  `(int32_t)(now - deadline)` 的有符号回绕惯用法，这是项目已有的实现假设，建议另行
  做可移植性审查；其余 signed-overflow/pointer-overflow 和不变量断言保留；
- spinlock harness 只覆盖无竞争的单线程 lock/unlock 和 preempt/IRQ 状态；并发自旋由
  Spinlock.tla 覆盖；
- waitqueue/mutex/rt_mutex harness 使用调度器/任务 block/unblock stub 和 peer-wakeup
  hooks；RTMutex 的二级链由手工构造的 H/M/L 状态加 PI 传播检查覆盖，不是完整调度器
  交错；
- 锁栈的 TLA+/C 映射和未完成 simulation obligations 见
  [lock-c-refinement.md](../../docs/verification/lock-c-refinement.md)；
- spinlock 用 stub 替代，没有建模并发获取；
- blocking、wakeup、timeout、PI、IRQ 交错和迁移依赖 TLA+ 模型和后续 CBMC 工作；
- 端口/汇编和 C11 原子语义仍是 refinement 计划中的 TCB。
