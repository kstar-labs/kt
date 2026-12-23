# Mutex.tla → mutex.c 人工 simulation proof 试点

状态：**人工 simulation proof 草稿/试点，不是机器检查的证明**。本文选择 mutex 作为第一个
C refinement 试点：`mutex.c` 的所有权、等待队列和任务状态与 `Mutex.tla` 的抽象状态
对应较直接；spinlock 的 owner/mode 主要存在于调用者上下文，已另写
[spinlock-simulation-proof.md](spinlock-simulation-proof.md) 作为内部锁 lemma。

## 1. 目标与边界

对应关系：

```text
Mutex.tla  ->  kernel/locking/mutex.c（以及 mutex_lock/mutex_unlock 的调用环境）
```

证明目标：对于遵守 API 合同的调用序列，C 状态的每一步执行，要么保持抽象状态不变
（stutter），要么对应 `Mutex.tla` 的一个 action；并且在每个可观察状态满足
simulation relation。`Mutex.tla` 的安全性质已由 TLC 检查：

```text
37 states generated, 19 distinct states found, no error
```

以下内容明确不在本次证明内：

- 内部 `mutex->lock` 的并发/IRQ 行为（更细的人工 refinement 见
  [spinlock-simulation-proof.md](spinlock-simulation-proof.md)；仍不是机器检查）；
- 调度器、任务 switch 和 `kt_task_block/unblock` 的完整实现；
- C11 atomics、编译器和硬件内存模型；
- panic/非法调用路径（递归加锁、非 owner 解锁、IRQ 中解锁等）；
- liveness、公平性和无饥饿；
- 机器检查的 C refinement（Frama-C/ACSL 或完整 simulation proof）。

## 2. 状态映射

### TLA+ 抽象状态

`Mutex.tla` 使用：

```text
owner    : Null | Task
state[t] : ready | blocked
waiters  : Seq(Task)
```

并满足：

```text
owner != Null => state[owner] = ready /\ owner not in waiters
waiters 中的任务都是 blocked
blocked 任务都在 waiters 中
waiters 无重复
```

### C 状态

C 实现中的相关状态是：

```text
mutex->owner
mutex->waiters（FIFO 链表）
task->state ∈ {NEW, READY, RUNNING, BLOCKED, DEAD}
task->links.wait
mutex->lock（内部 spinlock）
```

内部 spinlock 只用于保护 `owner` 和 `waiters` 的更新；本试点把它抽象为一条原子的
临界区，具体行为作为 TCB。

### Simulation relation R

定义任务映射：

```text
TaskOf(mutex->owner) = owner_abs 或 Null
StateAbs(t) =
    blocked    if task(t)->state = BLOCKED
    ready      if task(t)->state ∈ {READY, RUNNING}
```

只对活动任务建模；NEW/DEAD 任务不在本锁的抽象任务域内。

定义：

```text
R(C, A) ==
    owner_abs = TaskOf(C.mutex.owner)
    /\ A.waiters = [ task(t) in C.mutex.waiters，按链表顺序 ]
    /\ ∀ t: StateAbs(t) = A.state[t]
    /\ A.owner != Null => A.owner ∉ A.waiters
    /\ C.mutex.waiters 中所有任务当前都是 BLOCKED
```

内部的 `mutex->lock` 不属于抽象状态；在 lock/unlock 临界区之外，`R` 按持有内部锁时
的原子更新解释。内部锁的获取/释放作为 stutter，前提是内部锁满足互斥和正确的临界区
保护。

## 3. C 动作到 TLA action 的映射

| C 动作 | TLA action | 说明 |
|---|---|---|
| `kt_mutex_init`（quiescent） | `Init` | owner=NULL，waiters=<<>>，所有任务 ready |
| `kt_mutex_lock` 的空闲路径：`owner == NULL` 后设置 `owner=cur` | `Acquire(t)` | 内部锁下线性化 |
| `kt_mutex_lock` 的忙碌路径：`kt_task_prepare_block` 把当前任务插入 waiters | `Block(t)` | 同时把 C 任务状态置为 BLOCKED，TLA append 到 waiters |
| `kt_task_block()` | stutter | 调度器挂起当前任务；抽象状态已是 blocked |
| `kt_mutex_unlock` 且 waiters 为空：清 owner | `UnlockDirect(t)` | 内部锁下 |
| `kt_mutex_unlock` 且 waiters 非空：清 owner、删除头节点、`kt_task_unblock(head)` | `UnlockWake(t,w)` | 头节点 w 变为 READY，TLA 从 waiters 头部删除并置 ready |
| 被唤醒任务重新进入 `kt_mutex_lock` 循环 | `Acquire` 或 `Block` | 若 owner=NULL 则 Acquire；否则重新 Block |
| `kt_mutex_lock` 的防御性 wait 节点清理 | stutter | 正常情况下锁/唤醒已经移除节点；不改变抽象状态 |
| `kt_mutex_lock` 发现 `owner == cur` | 不允许 | 递归锁合同外，C 会 panic |
| `kt_mutex_unlock` 发现 `owner != cur` | 不允许 | 合同外，C 会 panic |
| 内部 spinlock 的 lock/unlock | stutter/TCB | 内部锁保证 owner/waiters 临界区原子性 |

## 4. Simulation 证明义务

### 4.1 初始状态

`kt_mutex_init` 后：

```text
mutex->owner = NULL
mutex->waiters 为空
所有活动任务为 READY/RUNNING
```

因此映射为 `owner=Null`、`waiters=<<>>`、所有任务 ready，即 `Mutex.tla` 的 `Init`。

### 4.2 Acquire

`kt_mutex_lock` 在内部锁下看到 `owner == NULL`，设置 `owner = cur` 后返回。映射到
`Acquire(cur)`：抽象 owner 变为 cur，任务仍为 ready（C 中是 RUNNING，映射到 ready）。
`OwnerReady` 和 `WaitersBlocked` 保持。

### 4.3 Block

`kt_mutex_lock` 在内部锁下看到 owner 非空且不等于 cur，调用 `kt_task_prepare_block`：
把 cur 置为 BLOCKED 并插入 waiters。映射到 `Block(cur)`：抽象状态 blocked，waiters
append cur。`BlockedInWaiters`、`WaitersBlocked`、`WaitersUnique` 保持。
之后的 `kt_task_block()` 只做挂起，映射为 stutter。

### 4.4 Unlock-empty

`kt_mutex_unlock` 在内部锁下确认 owner=cur、waiters 为空，清 owner。映射到
`UnlockDirect(cur)`。抽象 owner 为 Null，所有 waiters 状态保持。

### 4.5 Unlock-wake

`kt_mutex_unlock` 在内部锁下清 owner，删除 waiters 头节点 w，并调用
`kt_task_unblock(w)` 将 w 从 BLOCKED 变为 READY。映射到 `UnlockWake(cur,w)`：owner
变 Null，w 从 waiters 头部删除并变 ready。其他 waiters 仍 blocked。`WaitersBlocked`、
`BlockedInWaiters` 保持，且 w 不再位于 waiters。

### 4.6 被唤醒任务重新进入锁循环

w 被唤醒后，下一次 `kt_mutex_lock` 循环重新获取内部锁：

- 若 owner 仍为 NULL，执行 Acquire；
- 若其他任务已经取得 owner，执行 Block 并重新 append；
- 防御性清理不存在的节点不改变抽象状态。

这与 `Mutex.tla` 中 ready 任务可选 `Acquire`/`Block` 的行为一致。

### 4.7 内部 spinlock 与调度

内部 spinlock 的临界区保护了 owner 和 waiters 的原子更新。在 TCB 假设下，C 的
owner/waiters 更新可视为 TLA action 的原子执行；内部锁本身和 `kt_task_block()` 产生的
调度步骤对 mutex 抽象状态是 stutter。`kt_task_unblock` 的状态变化属于
`UnlockWake` 的线性化结果。

## 5. 关键假设/TCB

1. `mutex->lock` 是互斥的；其临界区提供 owner/waiters 的原子读写。内部锁的
   `Spinlock.tla` refinement 见 [spinlock-simulation-proof.md](spinlock-simulation-proof.md)，
   但目前仍是人工 proof，不是机器检查的结果。
2. `kt_sched_current()` 返回当前 RUNNING 任务；`kt_task_block()` 真正挂起当前任务并
   在 `kt_task_unblock()` 后恢复；`kt_task_unblock` 将 BLOCKED 变为 READY。
3. 任务 ID/对象在活动期间唯一，且一个任务不会同时处于两个 mutex 的 wait 列表中。
4. 调用者遵守合同：不递归加锁，不非 owner 解锁，不在 IRQ 上下文解锁，不在
   NEW/DEAD 状态调用，不违反内部锁的加锁顺序。
5. 所有临界区在内部 spinlock 的原子语义下执行；不考虑编译器和硬件重排；C11 atomics
   和内存模型作为端口/编译器 TCB。
6. 任务状态映射把 RUNNING/READY 合并为 TLA 的 ready；抽象模型不区分运行和就绪。

## 6. 仍缺少的证明工作

要变成完整、机械检查的 C refinement，需要继续做：

- 给 `mutex.c` 增加 ghost/ACSL 状态，写明 `owner_abs`、`waiters` 和任务状态的关系；
- 用 Frama-C/ACSL 验证顺序 C 状态关系、指针和链表前后条件；
- 把内部 spinlock、`kt_task_block/unblock` 和调度器调用点作为 refinement lemma；
- 证明每个 C 语句/临界区准确对应 TLA action 或 stutter，而不是当前的人工 macro-step
  论证；
- 加入 C11 atomics/weak memory 检查；
- 之后再用 spinlock、waitqueue、rt_mutex 的证明组合成锁栈 refinement。

本试点说明 C refinement 的**状态映射和动作对应已经可以写清楚**，并明确暴露了需要
由 spinlock/scheduler/memory-model 承担的假设；尚不能把其表述为已完成的形式化证明。
