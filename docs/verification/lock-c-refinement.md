# 锁栈 TLA+ → C refinement 记录

状态：已建立 TLA+ 模型、实际 C 代码 CBMC harness 和状态/动作映射；**尚未完成机械化的
refinement 证明**。这不是“已经证明 C 等于 TLA+”，而是 C refinement 的起点和当前证据。

范围：

- `Spinlock.tla` ↔ `kernel/locking/spinlock.c`
- `WaitQueue.tla` ↔ `kernel/locking/waitqueue.c`
- `Mutex.tla` ↔ `kernel/locking/mutex.c`
- `RTMutex.tla` ↔ `kernel/locking/mutex_rt.c`

## 1. 状态映射

### Spinlock

| TLA+ | C/调用上下文 |
|---|---|
| `owner` | 抽象为当前执行临界区的 CPU；C 的 `lock->lock` 本身只保存 0/1 |
| `state[c]` | `idle/spinning/holding` 对应调用者在 lock word 上的自旋/持有状态 |
| `mode[c]` | `plain`/`irq` 对应 `kt_spin_lock` 与 `kt_spin_lock_irqsave` 调用路径 |
| `preempt_disabled[c]` | 任务 `preempt_count` / 调用者的抢占禁用状态 |
| `irq_disabled[c]`、`irq_saved[c]` | 本地 IRQ flags；由 port 的 `kt_port_irq_save/restore` 保存和恢复 |

动作对应：

- `LockPlain` / `LockIrq` 对应 `kt_spin_lock` / `kt_spin_lock_irqsave`（先保存/禁用 IRQ，
  再关抢占、原子交换）；
- `SpinAcquire` 对应 atomic exchange 成功；
- `UnlockPlain` / `UnlockIrq` 对应 `kt_spin_unlock` / `kt_spin_unlock_irqrestore`。

### WaitQueue

| TLA+ | C |
|---|---|
| `cond` | 由 `kt_wait_queue_wait(cond,arg)` / update 回调表示的等待条件 |
| `waiters` | `wq->waiters` 链表中的节点 |
| `state[t]` | `kt_task.state`：READY/BLOCKED 等 |
| `TimeoutWake` 后节点残留 | tick timeout 唤醒不一定取得 wq 锁，可能暂时留下 stale 节点 |
| `SignalOne` / `SignalAll` | `kt_wait_queue_signal_one/all` 的 update + wake |

动作对应：

- `WaitBlock` 对应锁内重查条件后 `kt_task_prepare_block`；
- `SignalOneWake` / `SignalAll` 对应更新条件并在 wq 锁下唤醒；
- `CleanupStale` 对应等待者重新运行时清理 stale node。

### Mutex

| TLA+ | C |
|---|---|
| `owner` | `mutex->owner` |
| `waiters` 序列 | `mutex->waiters` FIFO 链表 |
| `state[t]` | 任务 READY/BLOCKED；当前 owner 不在等待链表 |
| `UnlockWake` | `kt_mutex_unlock` 取第一个 waiter，清 owner 并 `kt_task_unblock` |

约束：非递归；owner 不可同时在 waiters；被唤醒者重新进入 `mutex_lock` 的检查循环。

### RTMutex

| TLA+ | C |
|---|---|
| `owner[m]` | `mutex->owner` |
| `waiters[m]` | `mutex->waiters` 按 `pi.waiter_prio` 排序的链表 |
| `blockedOn[t]` | `task->pi.blocked_on` |
| `BasePrio` / `Effective` | 基础 RT 优先级 / `kt_task_effective_rt_prio()` |
| `pi.priority` 提升 | owner 持有锁链上的最大等待者优先级 |
| `pi.waiting` mirror | `task->pi.waiting` atomic，与 `blocked_on != NULL` 对应 |
| `held_locks` | `task->pi.held_locks` |

动作对应：

- `LockFree` 对应发现 owner == NULL 并 attach owner；
- `LockBlock` 对应发布 blocked_on、入等待队列、排序和 PI 传播；
- `UnlockEmpty` / `UnlockHandoff` 对应释放并直接把 owner 交给最高优先级等待者；
- `OwnerInheritsMax` 对应 `rtm_owner_boost/rtm_propagate_locked` 的继承上界；
- `NoWaitCycle` 是 **lock-order 环境假设**：模型只有在新增等待边不形成环时才允许阻塞；
  C 代码没有替代锁序合同，违反该合同仍可能形成 PI 环或触发深度 panic。

## 2. 当前 C-level 证据

CBMC harness 直接编译真实 C 文件：

- `spinlock_harness`：`spinlock.c` 的 init/lock/unlock、preempt 计数、IRQ save/restore 和
  nested irqsave；
- `waitqueue_harness`：`waitqueue.c` 的 cond 重查、update、signal_one/signal_all、
  stale timeout node 跳过和阻塞等待 hook；
- `mutex_harness`：`mutex.c` 的空闲获取、FIFO wake-one 和阻塞获取循环；
- `rt_mutex_harness`：`mutex_rt.c` 的 trylock/unlock、一级 PI 提升和直接 handoff；
  以及手工构造的二级 H→M→L 等待链，验证 owner 的 PI 优先级沿链传播。

这些 harness 使用 stub 替换调度器、上下文切换、任务阻塞、PI boost 回调，并在部分场景中
用 hook 模拟 peer wakeup。它们是 **bounded C 级检查**，不是完整的 refinement 证明。

## 3. TCB/假设

- C11 atomics/compiler barrier 和硬件内存模型；
- spinlock 临界区的原子交换和锁序；
- `preempt_count` 与 IRQ flags 的语义；
- `kt_task_block/unblock`、`kt_sched_set_pi_boost` 和 waitqueue 条件回调的合同；
- RTMutex 的无环等待图/合法锁序；
- waitqueue timeout 与 tick/path 的交互；
- 同优先级 RTMutex waiter 的 FIFO 顺序目前未由 TLA 模型证明。

以上不是“已证明”，只是当前模型和 C harness 的边界。

具体试点已经写在：

- [mutex-simulation-proof.md](mutex-simulation-proof.md)：把 `Mutex.tla` 的 owner、FIFO
  waiters 和任务状态映射到 `mutex.c`；
- [spinlock-simulation-proof.md](spinlock-simulation-proof.md)：把 lock word、plain/irq
  模式、preempt/IRQ 状态映射到 `Spinlock.tla`，作为 mutex 内部锁 lemma。

两份文档都逐项列出 C 动作、TLA action、TCB、证明义务和仍未做的事情；均为人工
simulation proof，不是机器检查证明。

## 4. 到完整 refinement 还缺什么

1. 定义并证明 TLA+ 状态到 C 状态（含链表/pointer/atomic）的 simulation relation；
2. 对每个 C 转移证明其对应一个 TLA+ action 或 stutter；
3. 将锁内临界区、IRQ 关闭和调度器调用点纳入同一个原子性论证；
4. 用 Frama-C/ACSL 或其他工具证明顺序 C 的状态关系和内存安全；
5. 用 GenMC/herd7 等检查 C11 atomics/weak memory；
6. 建立 IRQ、context switch、port/asm 的合同和最终 C/asm refinement。

下一步建议先选一个最小模块（spinflock 或 mutex）做 Frama-C/ACSL 或人工 simulation proof
试点，再扩展到 waitqueue/rt_mutex。
