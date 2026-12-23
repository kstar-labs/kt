# CBMC harness

当前已为 semaphore 和 completion 的非阻塞路径建立可运行 harness。

## 计划覆盖

- `kernel/locking/sem.c`：计数、`trydown`、`up`、无等待者路径和计数边界；
- `kernel/locking/completion.c`：`done`、`all_done`、`try_wait` 和计数边界；
- `kernel/locking/rwlock.c`：状态互斥和 reader/writer 计数字段；
- 后续再扩展到 `kernel/locking/waitqueue.c`、`mutex.c`、`mutex_rt.c` 与调度器关键路径。

## 约束

- 用 stub 替换 `kt_port_*`、`kt_host_panic`、架构依赖和上下文切换；
- 配置小任务池、`SMP=1/2` 和小 timeout；
- 只验证 C 级内存安全、整数/指针行为和可表达的状态不变量；
- 任意 IRQ 交错和自定义上下文切换继续由 TLA+ 模型覆盖，不用 CBMC 假装完整模拟调度器。

## 工具

Ubuntu 上可安装：

```sh
sudo apt-get install -y cbmc
```

## 运行

```sh
make verify-cbmc
```

当前使用 CBMC 5.95.1，配置为 `--function main --unwind 8`，并启用
signed-overflow、conversion 和 pointer-overflow 检查。当前结果：

- `sem_harness.c`：`VERIFICATION SUCCESSFUL`；
- `completion_harness.c`：`VERIFICATION SUCCESSFUL`。

## 当前限制

- 只覆盖无 waiter 的 non-blocking 路径；
- spinlock 用 stub 替代，没有建模并发获取；
- blocking、wakeup、timeout、PI 和 rwlock 的并发协议依赖 TLA+ 模型；
- `kernel/task.c` 和调度器关键路径尚未加入 CBMC。
