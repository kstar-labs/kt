# SMP bridge：每 CPU 调度基础、亲和性与跨核唤醒

- 日期：2026-12-15
- tag：`smp-bridge`
- 前提：`phase6-complete`
- 范围：把原计划 7b 的调度/唤醒基础提前实现；不含 7a fair 和 7c 迁移/负载均衡
- 协作说明：用户要求“先尝试多核，再进入阶段 7”；本阶段实现由 AI 完成，用户审查。

## 实现

- `include/cpu.h` / `kernel/cpu.c`
  - `struct cpu` 增加 `rq_lock`、`sleepq`、`resched_ipi_count`；
  - `smp_set_ap_scheduler()` 在 BSP 启动 AP 前决定是否在 AP 上初始化
    scheduler/idle/timer；
  - AP 入口创建静态 `ap-idle` 任务（AP 栈）、`sched_init()`、`timer_start()`，
    最后才置 `online`；
  - BSP 在 `cpu_init_bsp()` 中用 PIT 做一次 LAPIC timer 标定。
- `include/task.h` / `kernel/task.c`
  - `struct task` 增加 `cpu_affinity`、`sleep_node`；
  - `task_create_on(cpu, ...)`；`task_create()` 默认当前 CPU；
  - `task_init_ap_idle()` 初始化 AP idle task；
  - `task_prepare_block()` 在条件锁持有期间取本地 `rq_lock`，设置 BLOCKED、
    可选 deadline/sleepq、插入 wait_node；
  - `task_block()` 不再自行取消 wake_pending，统一由 scheduler 处理；
  - `task_unblock()` 委托 `sched_unblock()`；
  - `task_sleep_tick()` 改为扫描本 CPU sleepq 并调用 `sched_wake_locked()`；
  - `MAX_TASKS` 从 8 提高到 16。
- `include/sched.h` / `kernel/sched.c`
  - 每 CPU `sched_init()` 初始化 `rq_lock`/`runq`/`sleepq`；
  - `sched_enqueue()`/`sched_unblock()` 锁目标 CPU `rq_lock`、设置目标
    `need_resched`、必要时发 reschedule IPI；
  - `sched_wake_locked()` 是已持有目标 `rq_lock` 的锁内唤醒入口；on_cpu 时置
    wake_pending，否则 READY 入队；清除 sleepq/timeout；
  - `sched_schedule()` 先释放 `rq_lock`，再发布新 `cpu->current`，最后切换；
  - `sched_yield()` 仍是当前 CPU 的协作让出。
- `include/trap.h` / `arch/x86_64/trap.c`
  - 新增 `TRAP_VECTOR_RESCHED = 0xF1`；handler 只计数、置 `need_resched`、EOI；
  - timer handler 仍在 ISR 内调用 `task_sleep_tick()`，绝不调度。
- `include/lapic.h` / `arch/x86_64/lapic.c`
  - `lapic_timer_calibrate(hz)` 只在 BSP 调用一次；
  - `lapic_timer_start()` 使用已标定 ticks/interrupt，可在 AP 上启动周期
    timer，不再各自使用 PIT。
- `include/waitqueue.h` / `kernel/waitqueue.c` / `kernel/mutex.c`
  - wait/mutex 通过 `task_prepare_block()` 入队/阻塞；
  - wake/signal 在条件锁下摘除 wait_node 后调用 `task_unblock()`；
  - 删除 `wait_queue_detach_waiter()`；timer 不再取 waitqueue 锁；
  - 锁序固定为 condition lock -> target `rq_lock`。
- `include/selftest.h` / `tests/smp_selftest.c` / `Makefile`
  - 新增 `selftest=smp` / `make test-smp` / `make test-smp-matrix`；
  - 每 CPU stress worker、CPU0 controller、CPU1 wake worker、两个 mutex worker；
  - 测试 shared spinlock 计数、真实 BLOCKED 后的跨核 wait wake + IPI 计数、
    双 CPU mutex read-yield-write、每 CPU timer tick、canary 和 affinity。
- `kernel/main.c`
  - 解析 `selftest=smp`；
  - normal 和 SMP bridge 启用 AP scheduler；阶段 1a/2–6 单核 selftest 保持 AP
    direct idle。

## 关键不变量

- 任务固定 `cpu_affinity`；只有所属 CPU 的 `rq_lock` 能修改其 state/on_cpu/
  wake_pending/runqueue/sleepq 归属（远端通过目标 CPU 的 rq_lock）。
- `sched_schedule()` 不持有 `rq_lock` 跨 `task_switch_raw()`；`spin_unlock` 必须
  先于 `cpu->current` 更新。
- BLOCKED 任务被唤醒时，on_cpu 只记录 wake_pending；off-CPU 才 READY 入队。
- timer 只处理本 CPU sleepq，不取 waitqueue/mutex 锁；等待者自己清理残留
  wait_node。
- 单核阶段 1a/2–6 的 AP direct idle 与 timer masked 验收不变。

## 验证

最终代码（`make clean` 后重新构建）：

- `make test-smp SMP=2` 连续 5 次 PASS；
- `make test-smp SMP=4` 连续 5 次 PASS；
- `make test-smp SMP=8` 连续 3 次 PASS（额外验证，超出 7b 的 2/4 验收）；
- `make test-phase6`、`test-phase5`、`test-phase4`、`test-phase3`、`test-phase2`
  全部 PASS；
- `make test-matrix` 阶段 1a SMP=1/2/4 为 3/3 PASS；
- normal 启动 SMP=1/4/8 均进入 idle，无 panic；
- `make test-smp SMP=1` 被 Makefile 拒绝（`SMP>=2` 守卫）。

最终结果行：

```text
# SMP=2
smp: online=2/2
smp: cpus=2 stress=40000 mutex=256 resched1=1

# SMP=4
smp: online=4/4
smp: cpus=4 stress=80000 mutex=256 resched1=1

# SMP=8
smp: online=8/8
smp: cpus=8 stress=160000 mutex=256 resched1=1
```

三者均输出：

```text
TEST PASS: smp-affinity
TEST PASS: smp-spinlock
TEST PASS: smp-ipi-wake
TEST PASS: smp-mutex
TEST PASS: smp
```

串口快照：

- `docs/logs/smp-bridge-smp2.log`
- `docs/logs/smp-bridge-smp4.log`
- `docs/logs/smp-bridge-smp8.log`
- `docs/logs/smp-bridge-idle-smp{1,4,8}.log`（normal 启动）

## 失败、修复与负向注入

### 实现中发现的真实故障

1. **`preempt_enable: underflow`（阶段 3/4/5/6 回归时暴露）**
   - 首次改写 `sched_schedule()` 时，在 `spin_unlock(&cpu->rq_lock)` 之前就把
     `cpu->current = next`；`spin_unlock()` 对“旧 current”调用 `preempt_enable()`，
     但此时它看到的是 next 任务，于是扣到 next 的 `preempt_count`，在任务 1/2
     上 underflow。
   - 修复：锁内只发布 `prev/next` 的 state/on_cpu 与 runqueue 变更；`spin_unlock`
     时 current 仍为 prev；unlock 后再写 `cpu->current = next`，随后切换。
   - 约束已写入 ADR 0009 和 README 当前约定；`test-phase3/4/5/6` 均覆盖到。
2. **`smp selftest: cpu 0 scheduler is not ready`**
   - 自测最初在 BSP `sched_init()` 之前检查所有 CPU 的 `idle_task`。
   - 修复：先初始化 BSP scheduler/timer，再检查 AP/BSP readiness，最后创建任务。

### 负向注入（均已恢复并通过最终回归）

1. **去掉 reschedule IPI 发送**：`smp: no reschedule IPI was sent to cpu 1`
   panic（测试失败）。
2. **AP 不启动 timer**：controller 等每 CPU `timer_ticks` 时 10 s 超时（失败）。
3. **忽略 task affinity（所有任务钉 CPU0）**：wake worker 不在 CPU1，IPI 计数
   校验失败（失败）。
4. **把 spinlock acquire 改成非原子 test-and-set**：跨 CPU stress 计数变成
   `23153`（期望 `80000`），测试失败。
5. **去掉 on_cpu 保护，把 on_cpu 任务直接 READY 入队**：阶段 6
   `wake_pending was not recorded` panic（失败）。
6. **mutex 变 no-op**：SMP 双 CPU mutex 计数变成 `193`（期望 `256`），测试失败。

## 观察

- 早期 regression 的 underflow 说明“锁的释放会使用 per-task 的 preempt_count”
  这一细节必须在 SMP 调度器里显式建模；仅保证状态在锁内还不够。
- 采用每 CPU sleepq 后，timer ISR 不再取 waitqueue 锁；代价是 timeout 后
  wait_node 会短暂留在 waitqueue，直到等待者重新运行清理。这个短暂不一致是
  为锁序安全做的明确取舍。
- 单核阶段 2–6 的 AP 仍 direct idle，避免旧验收的 timer masked/计时语义被
  normal 多核启动改变；normal 与 SMP 测试则走真实 AP scheduler/timer。

## 请重点审查

1. `sched_schedule()` 的锁释放、`cpu->current` 发布顺序以及 `spin_unlock` 的
   preempt_count 语义；是否接受“锁内发布 state/on_cpu，锁外发布 current”；
2. `on_cpu`/`wake_pending` 在跨 CPU 唤醒和 scheduler 切换之间的状态机；
3. wait queue/mutex condition lock -> target `rq_lock` 的锁序、timer 不取条件锁
   的设计，以及 timeout 后 wait_node 延迟清理的取舍；
4. AP scheduler 启动模式、BSP 一次性 timer 标定、AP online 时序；
5. 没有迁移/负载均衡/公平调度，是否同意将 7c/7a 留到后续；
6. 任务池无全局锁、当前只在 BSP 创建任务的边界是否接受。


---

> 后续修订：阶段 7a 已在 per-CPU runqueue 之上加入 `sched_class`（fair/idle）、
> 权重/vruntime，并加入 READY/BLOCKED 的 `task_set_affinity`。SMP bridge 的
> rq_lock、timer、IPI、on_cpu/wake_pending 契约不变；其 selftest 在公平调度下
> 仍通过。见 `docs/adr/0010-fair-scheduler.md` 和
> `docs/stage-logs/phase7a-fair-affinity.md`。
