# 阶段 8：RT 调度类、唤醒抢占与 rt_mutex 优先级继承

- 日期：2026-12-15
- tag：`phase8-complete`
- 前提：`phase8a-complete`
- 范围：RT 优先级 1..99、FIFO/RR、per-CPU RT 队列、tick 语义、唤醒抢占、
  `rt_mutex` PI/PI 链、功能和性能验收
- 参考：avatar-next 的 RT class、`rt_mutex` 和 RT 测试设计；本轮只实现
  TASK_LEARNING_PLAN 阶段 8 列出的内容，不引入 RT throttling/DEADLINE。

## 实现

- `include/sched_prio.h`（新）
  - NORMAL/FIFO/RR policy、优先级 1..99、100 个 RT 优先级、RR 时间片 10 tick。
- `include/task.h`、`kernel/task.c`
  - task 增加 `sched_policy`、`rt_priority`、`pi_priority`、`rt_slice`、
    `pi_waiter_prio`、`yield_requested`、`rt_requeue_head`、
    `pi_blocked_on`、`held_rt_mutexes`。
  - `task_sched_is_rt()`、`task_effective_rt_prio_with_pi()`、
    `task_effective_rt_prio()`、`task_rt_is_rr_effective()`。
  - `task_create_rt_on()`/`task_create_rt()`；RT 任务创建时 pinned。
  - boot/idle/普通任务的 RT 字段和 PI 字段初始化。
- `include/cpu.h`
  - 每 CPU `rt_queue[100]` 与 `rt_bitmap[2]`。
- `include/sched_class.h`、`kernel/sched_fair.c`、`kernel/sched_idle.c`
  - `sched_class.tick` 返回 bool；RT class 排在 fair 前。
  - fair/idle tick 返回 true；`sched_class_rt` 声明。
- `kernel/sched_rt.c`（新）
  - `rt_enqueue`/`rt_dequeue`/`rt_pick_next`/`rt_tick`；
  - bitmap 选最高优先级；FIFO/RR；RR 时间片耗尽返回 true；
  - FIFO 当前任务 requeue 到队首、RR 过期/yield 到队尾；
  - `runtime_ticks` 统计扩展到 RT 任务。
- `kernel/sched.c`
  - 类表 `RT > fair > idle`；RT 队列/bitmap 初始化；`sched_tick()` 返回 bool。
  - `sched_yield()` 关中断设置 `yield_requested`；`sched_schedule()` 消费
    并按 RT FIFO/RR 规则决定 requeue head/tail。
  - 唤醒抢占判定 + self-IPI；`sched_enqueue`/`sched_unblock`/PI boost 在
    本地高优先级 RT 就绪时要求立即调度，远端沿用 reschedule IPI。
  - `sched_set_pi_boost()`：有效 class/priority 重算，READY/queued 任务
    先按旧优先级出队、再按新 class/priority 入队；RUNNING/BLOCKED 只更新
    字段；必要时发本地/远端 IPI。
  - effective-RT 任务在 `sched_enqueue`/`sched_unblock` 不做 fair 负载放置；
    `task_set_affinity` 拒绝 effective-RT 任务和 rt_mutex 等待者。
  - `sched_local_has_work_locked` 包含 RT bitmap，idle loop 不会漏掉 RT 任务。
- `kernel/timer.c`
  - tick 处理改为：`if (sched_tick()) need_resched = 1`；tick timeout 唤醒
    仍由 `task_sleep_tick()` 的唤醒路径设置 need。ISR 不调度。
- `include/rt_mutex.h`、`kernel/rt_mutex.c`（新）
  - 全局 `rt_mutex_pi_lock`，owner/waiters/held 链；
  - 等待者按 `pi_priority` 降序且同优先级 FIFO；
  - `rt_mutex_lock()` 阻塞前发布 BLOCKED，探测 owner 链并传播 PI；
  - `rt_mutex_unlock()` 直接转移所有权，旧/新 owner 重算提升，持 PI 锁
    且 IF=0 时唤醒新 owner；
  - `rt_mutex_trylock()`；非 owner unlock 返回 false；
  - `rt_mutex_task_is_waiting()` 供 affinity 迁移保护。
- 测试（新）
  - `tests/rt_order_selftest.c`、`tests/rt_wake_selftest.c`、
    `tests/rt_mutex_selftest.c`、`tests/rt_mutex_smp_selftest.c`；
    `tests/perf_selftest.c` 增加 RT FIFO 模式；
  - `include/selftest.h`、`kernel/main.c` 增加 `selftest=rt-order`、
    `rt-wake`、`rt-mutex`、`rt-mutex-smp`、`rt-perf`；
  - `Makefile` 增加各目标与 `test-rt` 串联目标。

## 验证

最终代码（含 affinity/RT 迁移保护）执行 `make clean` 后的完整回归：

- `test-phase7`：10/10 PASS；
- `test-matrix`：3/3 PASS；
- `test-phase2`…`test-phase6`：5/5 PASS；
- `test-perf SMP=1/4`：2/2 PASS；
- `test-rt`：`rt-order`、`rt-wake`、`rt-mutex`、`rt-mutex-smp`、
  `rt-perf SMP=1/4` 共 6/6 PASS；
- 合计 26 次 QEMU 启动全部 `RESULT: PASS`，无 `PANIC:`/`TEST FAIL`。

RT 功能结果：

```text
rt-order: fifo_a_ticks=5 trap_sched_delta=0
rt-order: rr_elapsed_ticks=10
rt-wake: signal_tick=2 worker_tick=2 worker_cpu=0
rt-mutex: ordinary_inversion medium_loops=9688832 owner_medium_loops=9688832
rt-mutex: pi_owner inherited_prio=80 medium_loops=0
rt-mutex: pi_chain m_pi=80 l_pi=80 medium_loops=0
rt-mutex-smp: l_cpu=1 h_cpu=2 l_pi=80 medium_loops=5232
```

- FIFO 任务在 5 个 tick 内没有被 tick 调度（`trap_sched_delta=0`），同优先级
  B 未运行；RR 在第 10 个 tick 轮转。
- self-IPI 立即唤醒验收中，waker 与 worker 记录了同一个 tick；不是等下一
  tick 的 fair 轮转。
- 普通 mutex 下 NORMAL owner 被 RT40 medium 延迟（medium 循环约 9.69e6）；
  rt_mutex 下同一场景 owner 继承 80，RT40 medium 循环为 0。
- H(80)->M(60)->L(50) 两级 PI 链在 RT65 medium 就绪时 L/M 均获得 80，
  medium 未运行；跨 CPU（L CPU1、H CPU2）场景同样成功。

最终 clean 回归中的性能（ns，RT FIFO main + fair hog，1 ms 绝对 deadline，
2000 samples）：

```text
fair SMP=1: p50=2069 p99=10749 p999=34823 max=36340
fair SMP=4: p50=2121 p99=9502  p999=75252 max=85780
RT   SMP=1: p50=2327 p99=13918 p999=101048 max=122503
RT   SMP=4: p50=2151 p99=9330  p999=66465 max=127015
```

最终回归与额外 3 次运行合计，p50/p99/p999/max 的范围：

```text
fair SMP=1: p50 1937-2069  p99 6002-13383  p999 16098-118633  max 17833-136192
RT   SMP=1: p50 1969-2327  p99 4507-13918  p999 40213-107077  max 61318-122503
fair SMP=4: p50 1932-2121  p99 7870-13670  p999 37113-75252   max 62751-85780
RT   SMP=4: p50 2008-2181  p99 5678-12009  p999 18960-108826  max 21809-133416
```

所有性能运行 `overruns=0 early=0`，`hog_iters` 非零。这个场景只有一个
fair hog，main 大部分时间睡眠；两种 class 的 p50 都在 2 µs 左右，
p999/max 明显受 QEMU/KVM 宿主抖动影响。RT 在这次比较里并不保证每一项都
更低；RT 的确定性主要由优先级/FIFO/RR/PI 测试验收，性能对照用于记录
当前观测路径下的实际数据。

串口快照：

- `docs/logs/phase8-rt-order.log`
- `docs/logs/phase8-rt-wake.log`
- `docs/logs/phase8-rt-mutex.log`
- `docs/logs/phase8-rt-mutex-smp4.log`
- `docs/logs/phase8-rt-perf-smp1.log`、`docs/logs/phase8-rt-perf-smp4.log`
- `docs/logs/phase8-perf-fair-smp1.log`、`docs/logs/phase8-perf-fair-smp4.log`

## 失败、修复与自查

- 最初 `rt_mutex_lock()` 把“睡眠后被直接转移所有权”误判成递归锁并 panic。
  修复：增加 `waited` 状态，在 owner==cur 时区分首次递归调用和唤醒后
  接收所有权。
- `sched_set_pi_boost()` 的 READY 任务本地/远端 kick 条件曾混用目标判断；
  改为先在目标 CPU 上判定 `sched_ready_preempts_current_locked()`，再按
  本地 self-IPI/远端 reschedule IPI 分发。READY 任务改为先按旧优先级
  出队、再修改 pi/class 并入队，避免依赖出队扫描兜底。
- PI 提升与 RR 的交互最初把“任意非零 pi”都当作 FIFO；这会让只需继承
  更低/相同优先级的 RR 任务失去 RR 语义。改为 effective RR 判定：
  只有继承值严格高于基础优先级时才按 FIFO 处理，tick/requeue 尾判断也
  统一使用该判定。
- `task_set_affinity()` 增加 effective-RT 和 rt_mutex 等待者保护，避免在
  PI 图/等待节点仍被引用时迁移任务。
- 测试代码里把 `volatile` 指针传给原子 API 触发 `-Werror`；RT 测试改用
  普通字段配原子读/写，和阶段 8a 的同类修正一致。
- 没有运行期功能失败；性能尾部有宿主抖动，未用单次数据下结论。

## 观察

- `sched_tick()` 的返回值让“tick 是否是调度点”由 class 决定，fair/idle
  的行为保持不变；RT FIFO 不再因每个 tick 设置 need，RR 只在 10 tick
  到期时设置。
- self-IPI 立即唤醒在同 CPU 测试中可观测；远端唤醒和 PI 提升在 SMP=4
  跨核测试中也通过。IRQ-off/spinlock/preempt_count 边界仍由原有契约
  保护，不在 ISR 或持锁路径直接调度。
- RT 任务不参与负载均衡；`task_set_affinity()` 对 effective-RT 和
  rt_mutex 等待者返回 false。当前测试都在 pinned RT 任务上运行。
- rt_mutex 使用全局 PI 锁；等待、所有权转移和 PI 传播在 SMP=4 上通过，
  但没有等待超时/死锁检测/owner 退出释放。NORMAL owner 在提升期间不推进
  fair vruntime，恢复 fair 时沿用提升前的值。
- 每 CPU RT 队列/bitmap 让 `pick_next()` 不需要扫描全部任务；100 个优先级
  的数组在当前静态任务规模下没有优化成 3 个优先级 bitmap 的必要。

## 请重点审查

1. FIFO 当前任务 requeue head、同优先级不因无关 need 轮转的规则；RR 在
   PI 继承值不高于基础优先级时保持 RR 的语义。
2. self-IPI 唤醒路径是否应该只在更高 RT 就绪时触发，以及 `sched_yield()`
   用 per-task `yield_requested` 的边界。
3. `rt_mutex` 全局 PI 锁、直接所有权转移、持 PI 锁且 IF=0 下
   `task_unblock()` 的锁顺序与延迟；是否需要改为 per-mutex 锁。
4. effective-RT/rt_mutex 等待者拒绝 affinity 迁移是否合理；后续 RT 迁移
   必须同时处理 PI 图和等待节点。
5. 性能对照场景太轻（一个 fair hog、main 大部分时间睡眠），是否要补
   多 hog/多 RT 优先级/CPU 隔离/IRQ 风暴场景。
6. 当前未实现 RT throttling、DEADLINE、RT 负载均衡、死锁检测和 owner
   退出自动释放；这些应在后续哪一阶段补。
