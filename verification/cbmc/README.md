# CBMC harness

当前有七个可运行的 bounded harness，均通过 CBMC 5.95.1：

- `sem_harness.c`：semaphore 非阻塞 `trydown`/`up` 路径；
- `completion_harness.c`：completion 非阻塞 `complete`/`complete_all`/`try_wait` 路径；
- `rwlock_harness.c`：rwlock 非阻塞 trylock/unlock，以及 waiter 唤醒和 writer 直接交接；
- `task_harness.c`：任务 storage 配置、句柄 generation 和 stack canary；
- `task_join_harness.c`：join 回收、扩展 release、slot/generation 维护和重复 join 拒绝；
- `task_block_harness.c`：`kt_task_prepare_block()` 的 wait queue/sleepq 状态；
- `scheduler_harness.c`：scheduler 初始化、current、need_resched、tick、kick、
  CPU-pair 锁序和 idle→ready 的 `kt_sched_schedule()` 状态转换。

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
- task/task_join/task_block 和 scheduler 使用 `--drop-unused-functions`，避免把未调用
  路径的链接依赖当作 checked code；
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
task_join_harness   : VERIFICATION SUCCESSFUL
task_block_harness  : VERIFICATION SUCCESSFUL
scheduler_harness   : VERIFICATION SUCCESSFUL
```

## 覆盖限制

- semaphore/completion 只覆盖无 waiter 的 non-blocking 路径；
- rwlock 覆盖 waiter 唤醒和 writer 优先/直接交接的 dispatch，但不覆盖
  `read_lock()`/`write_lock()` 的阻塞获取循环；
- task harness 不覆盖 create；task_join harness 将 wait queue 等待 stub 为立即返回；
  task_block harness 不调用会真正切换任务的 `kt_task_block()`；
- scheduler harness 的 fair pick_next 是 harness stub，不覆盖 enqueue/unblock、
  RT/fair class 内部逻辑和 context switch；
- spinlock 用 stub 替代，没有建模并发获取；
- blocking、wakeup、timeout、PI、IRQ 交错和迁移依赖 TLA+ 模型和后续 CBMC 工作；
- 端口/汇编和 C11 原子语义仍是 refinement 计划中的 TCB。
