# logs

每个里程碑的原始串口测试日志快照。`build/` 下的日志会被 `make clean` 删掉，
这里的快照随对应阶段的 tag 一起保留。`*.log` 里的 CR/LF 是串口原始字节，
`.gitattributes` 把它们按字节保留。

- `phase1a-1-smp{1,2,4}.log`：阶段 1a-1 的 boot-serial 自测输出。
- `phase1a-2-idt-smp1.log`：IDT/INT3 自测。
- `phase1a-3-lapic-smp1.log`：per-CPU/LAPIC/自 IPI/hlt 唤醒。
- `phase1a-4-smp{1,2,4}.log`：阶段 1a-4 全量自测（SMP matrix）。
- `phase1a-4-idle-smp4-serial.log`：不带 selftest 的正常启动串口输出。
- `phase1a-4-idle-smp4-qmp.txt`：正常启动后通过 QEMU QMP 读取的每核
  `RIP/RFL/HLT/CS/CR0/CR3` 摘要，用于确认四核都在 idle 循环中。
- `phase2-task-switch-smp1.log`：阶段 2 的手工 A/B task 切换、callee-saved
  与 stack canary 验收。
- `phase3-sched-smp1.log`：阶段 3 的 4 worker × 5 轮 FIFO 协作调度、idle
  回退、无 timer 与状态/canary 验收。
- `phase3b-list-smp1.log`：移植 list 后的阶段 3 回归，额外包含
  `TEST PASS: list` 自检。
- `phase4-preempt-smp1.log`：阶段 4 的 1 kHz timer 抢占、trap 返回调度、
  need_resched/irq_depth、console 锁长行原子性验收。
- `phase5-locks-smp1.log`：阶段 5 的 per-task preempt_count、普通 spinlock
  持锁时不抢占、irqsave 暂停本地 tick 与恢复后 pending IRQ、console 锁迁移验收。
- `phase6-block-smp1.log`：阶段 6 的 BLOCKED/wait queue、tick 超时、
  wake-before-block、128 轮生产/消费和 mutex 竞争验收。
- `smp-bridge-smp{2,4,8}.log`：SMP bridge 的每 CPU affinity、跨 CPU
  spinlock、真实阻塞后的跨核 wait/IPI 唤醒和双 CPU mutex 验收。
- `smp-bridge-idle-smp{1,4,8}.log`：normal 多核启动（每 AP 启动
  scheduler/idle/timer）后进入 idle 的串口输出。
- `phase7a-fair-smp1.log`：阶段 7a fair 类权重/vruntime、3 任务 1:2:1
  固定 200-tick 窗口与 idle fallback 验收。
- `phase7a-affinity-smp{2,4,8}.log`：READY 迁移 IPI、BLOCKED 超时
  sleepq/deadline 重基和 running-task 迁移拒绝验收。
- `phase7c-balance-smp4.log`：阶段 7c unpinned 创建放置、pinned 隔离、
  唤醒放置和 idle pull 功能验收。
- `phase7c-stress-smp4.log`：阶段 7c 64 轮 block/wake 迁移压力（SMP=4）。
- `phase7c-stress-smp8.log`：阶段 7c 64 轮 block/wake 迁移压力（SMP=8）。
- `phase8a-perf-fair-smp1.log`：阶段 8a RT 前置基线（fair main + fair hog，
  CPU0，1ms 绝对 deadline，SMP=1；含 time/timer 模式、总延迟、timer IRQ 和观测行）。
- `phase8a-perf-fair-smp4.log`：同一基线在 SMP=4 启动下的结果（AP direct idle）。
- `phase8-rt-order.log`：阶段 8 RT 优先级/fair 抢占/FIFO/RR 顺序验收
  （`trap_sched_delta=0`，`rr_elapsed_ticks=10`）。
- `phase8-rt-wake.log`：同 CPU fair waker 唤醒 RT80 worker 的 self-IPI
  立即抢占验收（signal/worker tick 相同）。
- `phase8-rt-mutex.log`：普通 mutex 反转对照、NORMAL owner 继承 80 和
  两级 `rt_mutex` PI 链（RT65 medium 未能运行）。
- `phase8-rt-mutex-smp4.log`：SMP=4 跨 CPU rt_mutex PI（L CPU1、H CPU2）。
- `phase8-rt-perf-smp1.log`、`phase8-rt-perf-smp4.log`：RT FIFO 80 main +
  fair hog 的 1ms deadline 性能快照（与 `phase8-perf-fair-smp{1,4}.log` 对照）。
- `phase8-perf-fair-smp1.log`、`phase8-perf-fair-smp4.log`：阶段 8 后重新
  固化的 fair 1ms 基线，用于与 RT FIFO 结果对照；常开观测开销相同。
