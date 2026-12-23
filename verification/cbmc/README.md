# CBMC harness（下一阶段）

当前仅建立目录和约束，还未提交可运行的 harness。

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

当前尚未把 CBMC harness 接入 `make verify`。
