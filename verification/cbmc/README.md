# CBMC harness

当前有五个可运行的 bounded harness，均通过 CBMC 5.95.1：

- `sem_harness.c`：semaphore 非阻塞 `trydown`/`up` 路径；
- `completion_harness.c`：completion 非阻塞 `complete`/`complete_all`/`try_wait` 路径；
- `rwlock_harness.c`：rwlock 非阻塞 trylock/unlock 路径；
- `task_harness.c`：任务 storage 配置、句柄 generation 和 stack canary；
- `scheduler_harness.c`：scheduler 初始化、current、need_resched、tick、kick
  和 CPU-pair 锁序。

## 运行

```sh
make verify-cbmc
```

当前配置：

- `--function main`、`--conversion-check`、`--signed-overflow-check`、
  `--pointer-overflow-check`；
- 全部启用 `--unwinding-assertions`；
- semaphore/completion/rwlock/task 使用 `--unwind 8`；
- scheduler 使用 `--unwind 128`，覆盖 `kt_sched_init()` 的 100 个 RT 优先级循环；
- task 和 scheduler 使用 `--drop-unused-functions`，避免把未调用路径的链接依赖分析
  当作 checked code；
- stubs：
  - `stubs.c`：端口、spinlock、task/scheduler/time 基本 stub；
  - `sched_stubs.c`：scheduler 专用 stubs，保留真实的 `kt_sched_current()`。

## 当前结果

```text
sem_harness         : VERIFICATION SUCCESSFUL
completion_harness  : VERIFICATION SUCCESSFUL
rwlock_harness      : VERIFICATION SUCCESSFUL
task_harness        : VERIFICATION SUCCESSFUL
scheduler_harness   : VERIFICATION SUCCESSFUL
```

## 覆盖限制

- semaphore/completion/rwlock 只覆盖无 waiter 的 non-blocking 路径；
- rwlock 不覆盖 blocking、writer 优先、handoff 和 waiters；
- task harness 不覆盖 create/join/exit/block/unblock 和真实调度器；
- scheduler harness 不覆盖 enqueue/schedule/unblock、context switch、RT/fair
  selection 或 IRQ handler；
- spinlock 用 stub 替代，没有建模并发获取；
- blocking、wakeup、timeout、PI、IRQ 交错和迁移依赖 TLA+ 模型和后续 CBMC 工作；
- 端口/汇编和 C11 原子语义仍是 refinement 计划中的 TCB。
