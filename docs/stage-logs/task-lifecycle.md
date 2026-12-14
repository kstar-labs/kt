# 任务生命周期：DEAD、exit、join 与静态槽回收

阶段 8 后的生命周期扩展。目标不是先做 VM，而是先补齐 bare VM 所需的
“可结束、可等待、可回收”内核任务基础。

## 实现

- 新增 `TASK_STATE_DEAD`。
- `task_bootstrap()` 在入口返回后调用 `task_exit(0)`，入口返回不再是 panic。
- `task_exit(status)`：正常 RUNNING、非 idle 上下文退出；写 `exit.status`
  和 `DEAD` 后调用 `sched_schedule()`，永不返回。
- 新增 `struct task_exit_state exit`：`status`、`done`、`claimed`。
- `task_exit()` 不在切换前唤醒 joiner。下一个任务在 `sched_finish_switch()`
  签收 switch-out 之后调用 `task_exit_ready()`，在 join wait-queue 锁下设置
  `exit.done` 并唤醒等待者。这样 DEAD 不等于内核栈/TCB 可回收。
- `task_join(target, &status)`：claim 目标后阻塞等待 `exit.done`；成功时
  检查 canary、确认任务已 off-CPU，清空 identity 并把槽位恢复为 `NEW`。
  self、idle、NEW/已回收、已被别人 claim 的目标返回 false。
- 新增全局 `task_pool_lock`，保护任务槽分配/初始化、join claim 和槽位回收。
- `task_init_state()` 初始化新增的 `exit` 字段组。
- 调度器处理当前任务为 DEAD 的分支：不重新入队，签收后唤醒 joiner。
- `task_set_affinity()`/`task_set_weight()` 拒绝 NEW/DEAD 任务。

## 关键顺序

```text
task_exit(status)
  -> rq_lock: exit.status=status, state=DEAD
  -> sched_schedule(): 选择 next, 发布 cpu.switching_out/finish_task
  -> arch_context_switch(prev, next)
  -> next 运行 sched_finish_switch()
       -> 清 cpu.switching_out/finish_task
       -> task_exit_ready(prev): exit.done=true + 唤醒 joiner
  -> 只有这时 task_join() 才能复位槽位
```

如果像旧设计那样在 `task_exit()` 一置 DEAD 就唤醒 joiner，joiner 可以在
退出任务还踩着自己的栈时调用 `task_create()`，SMP 下新任务会覆盖旧内核栈。
本项目把回收门槛放在 switch-out 签收，而不是 DEAD 状态本身。

## 任务池锁与锁顺序

- `task_pool_lock` 只保护槽位/identity/exit 生命周期，不包围 `rq_lock` 或
  wait-queue 锁；任务状态仍由所属 CPU 的 `rq_lock` 保护。
- join wait-queue 路径保持 condition lock -> target `rq_lock`。
- `sched_finish_switch()` 先释放 `rq_lock`，才进入 `task_exit_ready()` 的
  wait-queue；避免反向锁序。
- `task_join()` 回收前验证 DEAD、`done`、`cpu.on_cpu=false`、
  `cpu.switching_out=false`。

## 退出约束

- 要求 IF=1、preempt_count=0、普通 RUNNING 任务；IRQ、idle、持锁上下文会
  panic。
- 持有 `rt_mutex` 会 panic；普通 mutex/wait 对象没有集中持有计数，必须由
  任务退出前自行释放，本阶段不自动回收。
- 未 join 的 DEAD 任务永久占槽；没有父任务、自动 reaper、join 超时/取消、
  引用计数或 generation；join 成功后旧 `struct task *` 失效。

## 测试

新增 `tests/task_exit_selftest.c`，可通过：

```sh
make test-task-exit SMP=1
make test-task-exit SMP=4
make test-task-exit-matrix
```

控制器为 CPU0 的 RT99 任务，worker 在 SMP>1 时放在 CPU1。覆盖：

1. `TEST PASS: task-join-invalid`：self join 和 idle join 返回 false。
2. `TEST PASS: task-exit-entry-return`：入口返回以 status 0 退出；重复 join
   同一已回收槽位返回 false。
3. `TEST PASS: task-exit-status`：显式 `task_exit(42)` 返回 42。
4. `TEST PASS: task-join-blocking`：目标睡眠后才退出，joiner 在 join 中等待，
   并以 status 7 返回。
5. `TEST PASS: task-exit-zombie`：先让目标死亡并完成签收，再 join 已死亡任务。
6. `TEST PASS: task-exit-pool-reuse`：超过任务池容量的 64 轮创建/回收。
7. `TEST PASS: task-exit`：汇总并通过。

SMP=1 与 SMP=4 输出汇总之行分别为
`task-exit: worker_cpu=0 created=68 reaped=68 reuse=64` 和
`task-exit: worker_cpu=1 created=68 reaped=68 reuse=64`。

额外连续运行 10 次 SMP=4 lifecycle 测试全部通过；另手动跑了一次 SMP=8
lifecycle 测试也通过。

完整 clean 回归共 28 次 QEMU 启动全部 PASS：既有阶段 1a/2–7、phase 8a、
RT order/wake/mutex/mutex-smp/rt-perf，以及新生命周期 SMP=1/SMP=4 两次。
