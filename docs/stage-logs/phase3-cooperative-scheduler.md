# 阶段 3：协作式调度器

- 日期：2026-12-15
- tag：`phase3-complete`
- 范围：per-CPU current/run queue/idle、FIFO 协作式调度、4 任务 yield 轮转

> 协作说明：用户于 2026-12-15 明确选择“AI 写实现、用户审查”；阶段 2/3
> 按此执行，原计划中 switch/调度器/锁由用户先写的默认分工已被放宽。
>
> 后续更新（`list-port`）：按用户要求移植 Avatar 的 `list_t/list_node_t`，
> run queue 从自写单链 `on_rq/rq_next` 改为 `list_t runq` + `task.run_node`，
> 并新增 `TEST PASS: list` 自检。下面关于 `on_rq/rq_next` 和 `runq_len`
> 的记录是 list-port 之前的阶段实现历史；当前代码以 list.h 为准。

## 实现

- `include/cpu.h`
  - `struct cpu` 增加 `current`、`idle_task`、`runq_head`、`runq_tail`、
    `runq_len`，全部在 `this_cpu()` 的 per-CPU 控制块中；
- `include/task.h` / `kernel/task.c`
  - `struct task` 增加 `on_rq`、`rq_next`；
  - `task_switch_raw()` 是调度器的低层切换，只检查指针/IF；
  - 阶段 2 的 `task_switch()` 保留状态检查与切换，供手工 selftest 使用；
- `include/sched.h` / `kernel/sched.c`
  - `sched_init(&task_boot)`：把当前运行的 boot task 设为 CPU0 的
    current 和 idle_task；run queue 初始为空；
  - `sched_enqueue()`：把 READY、未入队、非 idle/非 current 的任务追加到队尾；
  - `sched_schedule()`：
    1. 要求 IF=0、current RUNNING 且不在队列；
    2. 非 idle current 先置 READY 并入队尾；
    3. 从队头取下一个；队空回退 idle；
    4. `next == current` 时不切换，只恢复 RUNNING；
    5. 校验 next READY 且有保存的 SP，更新 current/状态后
       `task_switch_raw()`；
  - `sched_yield()` 调用 `sched_schedule()`；
  - idle task 永不入队；它不在 CPU 上时为 READY，运行时为 RUNNING；
- CPU0 正常 idle 路径
  - `main.c` 在无 selftest 时先 `task_init_boot()` + `sched_init(&task_boot)`，
    再让 boot/idle task 进入 `cpu_idle_loop()`；
  - AP 仍走阶段 1a 的 direct idle，阶段 3 不初始化 AP 调度器；
- `kernel/sched_selftest.c`
  - 初始化后先在“无 runnable 任务、current 是 idle”的状态调用一次
    `sched_schedule()`，验证不切换并打印 `TEST PASS: sched-idle`；
  - 创建 4 个 worker，全部入队后从 idle 调度到第一个 worker；
  - worker 通过 `sched_yield()` 轮转，每个 5 轮；
  - 最后一个 worker 校验：
    - 每个 worker 恰好 5 次；
    - 当前 worker RUNNING，其他 3 个 worker READY 且 on queue；
    - run queue 长度 3，队列无环、无 current/idle；
    - boot/idle task READY 且不在队列、idle_task 指针仍是 `task_boot`；
    - boot 与所有 worker 的栈 canary；
    - LAPIC timer 仍 masked、IF=0；
  - 输出 `sched: tasks=4 rounds=5`、
    `TEST PASS: sched-no-timer`、`TEST PASS: sched-round-robin`、
    `TEST PASS: sched`，然后由 worker 任务调用 debug-exit 结束。
- `arch/x86_64/lapic.c` / `include/lapic.h`
  - 增加只读 `lapic_timer_masked()`，供阶段 3 验收确认 timer LVT 未被打开；
- `Makefile`
  - 新增 `make test-phase3`，要求 SMP=1；日志写到 `build/smp1/test-phase3.log`；
  - 新源文件：`kernel/sched.c`、`kernel/sched_selftest.c`。

## 契约 / 不变量

- `current`、`idle_task`、run queue 都是 per-CPU；不自建全局镜像。
- 非 idle 的 READY 任务在队列上；RUNNING 任务不在队列上；idle 任务永不入队。
- 调度器入口要求 IF=0；阶段 3 没有 timer/need_resched/抢占。
- `task_switch_raw()` 不修改任务状态和 run queue；状态/队列由调度器维护。
- 正常的 4 个 worker 只通过 `sched_yield()` 让出 CPU；初始从 idle 调度到
  worker 是启动阶段的显式调度，不是 timer 抢占。
- CPU0 的 idle task 就是 boot task（boot stack）；没有独立 idle task/栈。
  阶段 3 的 idle 验收只覆盖“idle task 为 current 且队列空”的回退；非 idle
  current 因 block/exit 回到 idle 的路径等后续阶段引入状态后再测试。
- 没有 task exit/block/wait queue/mutex；任务入口不得返回。

## 测试与结果

阶段 3：

```bash
make test-phase3
```

最终串口输出：

```text
boot: BSP reached C (magic=0x2badb002 info=0x9500 flags=0x24f)
boot: cmdline "/home/ajax/Desktop/Project/Kernel/task-lab/build/smp1/kernel.bin selftest=sched"
cpu 0: online apic_id=0
smp: online=1/1
TEST PASS: sched-idle
sched: tasks=4 rounds=5
TEST PASS: sched-no-timer
TEST PASS: sched-round-robin
TEST PASS: sched
```

同一测试在最终代码上连续运行 5 次，全部 PASS。原始串口日志：
`docs/logs/phase3-sched-smp1.log`。

回归：

- `make test-phase2`：PASS；
- `make test-matrix`：阶段 1a 的 SMP=1/2/4 3/3 PASS；
- 正常启动（无 selftest）走到 `idle: no selftest requested; entering idle loop`，
  无 panic；
- `make test-phase3 SMP=2` 被 Makefile 明确拒绝。

负向验证（测试本身能抓错）：

- 临时在 `sched_schedule()` 的 requeue 路径中故意丢掉某个 worker 的入队：
  `PANIC: sched test: runq_len=2, expected 3`，harness 判 FAIL，证明轮转测试
  不只看总进度，也检查队列/任务状态一致性。

## 观察 / 风险

- idle 回退目前只在“idle task 初始为 current、run queue 为空”时验收。
  不能从正在运行的非 idle 任务自然进入 idle，因为阶段 3 禁止 block/exit；
  这是计划边界，不是用 fake 状态绕过。
- `sched_schedule()` 目前要求 current 为 RUNNING 且会将其重新入队；后续
  block/exit 必须扩展非 READY 状态和不入队的调度路径。
- 阶段 4 的 timer ISR/trap 返回调度需要接入 `need_resched` 和
  `sched_schedule()`；当前调度器要求 IF=0，而 idle 的 `sti; hlt` 不能直接
  调用调度器，必须重新设计进入/退出路径。
- AP 仍没有 task 化 idle、每 AP run queue 或 SMP 迁移；阶段 3 验收固定 SMP=1。
- CPU0 idle 使用 boot stack；未来 boot stack 生命周期变化时要重新审查。
- console 仍未加锁，阶段 4 启用 timer 抢占前必须先完成 ADR 0003 的串行化。

## 供审查的问题

1. 为什么 `sched_schedule()` 要求 current 不在队列且 IF=0？未来的 ISR 返回
   路径如何满足这两个前置条件，而不是在 ISR 里切换？
2. 为什么 idle task 不进入 run queue，而 boot task 可以直接成为 CPU0 idle？
3. 为什么把 `task_switch_raw()` 和阶段 2 的 `task_switch()` 分开？状态归属
   在哪一层？
4. 阶段 4 如何把 timer ISR 的 `need_resched`、trap 返回和调度器连接起来，
   同时保持“ISR 内不切换”？
5. 为什么阶段 3 的 idle 测试只在初始空队列路径验证？要实现非 idle 任务
   block 后进入 idle，需要哪些新状态/路径？
6. 把 per-CPU 状态搬到 AP 时，哪些字段已经具备、哪些还缺（per-CPU idle task、
   任务 CPU 归属、迁移锁等）？

下一步是阶段 4：LAPIC timer、trap 返回调度、`need_resched`、抢占，以及
在打开 timer 抢占前完成 console 串行化。


---

> 后续修订：阶段 7a 将 run queue 升级为 fair 类的 vruntime 排序队列，
> `sched_schedule()` 通过类优先级表选择策略。阶段 3 没有 timer，所有 fair 任务
> vruntime 相同，因此该阶段的等权 round-robin 验收仍保持通过；见
> `docs/adr/0010-fair-scheduler.md`。
