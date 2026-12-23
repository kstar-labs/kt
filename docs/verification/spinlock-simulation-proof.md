# Spinlock.tla → spinlock.c 人工 simulation proof 试点

状态：**人工 simulation proof 草稿/试点，不是机器检查的证明**。这是锁栈的第二个
refinement 试点，目标是关闭
[mutex-simulation-proof.md](mutex-simulation-proof.md) 中“内部 `mutex->lock` 仍作为
TCB”这一假设，至少达到人工证明的层级。

## 1. 为什么选 spinlock

- `spinlock.c` 只有 46 行，是锁栈里最小的 C 实现；
- 它的核心只有 lock word 的 atomic exchange/release，以及 preempt/IRQ 包装；
- mutex 的内部锁就是 spinlock，先证明这个 lemma 可以把 mutex 证明中的内部锁假设
  替换成一个明确的 refinement 结果；
- 代价是 C 实现不保存 owner/mode，因此本试点必须显式使用 ghost/调用者状态；这也是
  spinlock 与 mutex 证明最不同的地方。

## 2. 范围与边界

对应：

```text
Spinlock.tla  ->  kernel/locking/spinlock.c
```

本次覆盖：

- plain `kt_spin_lock` / `kt_spin_unlock`；
- irqsave `kt_spin_lock_irqsave` / `kt_spin_unlock_irqrestore`；
- lock word 的 atomic exchange、原子 release；
- 调用者 preempt/IRQ 状态与抽象 `mode`/flag 的对应。

不在本次范围内：

- C11 内存模型、编译器和硬件排序（TCB）；
- 中断控制器、`kt_preempt_enable` 可能触发的调度器行为（TCB）；
- 多层/递归 spinlock、锁顺序、liveness/fairness；
- 对 C 语句逐条生成的 Frama-C/ACSL 证明；
- 完整的 context-switch/port/asm refinement。

## 3. 抽象状态

`Spinlock.tla` 的状态：

```text
owner                : Null | CPU
state[c]             : idle | spinning | holding
mode[c]              : none | plain | irq
irq_disabled[c]      : BOOLEAN
irq_saved[c]         : BOOLEAN
preempt_disabled[c]  : BOOLEAN
```

TLC 已验证其不变量（37 states generated / 17 distinct）：

```text
holding 与 owner 一致；spinning 的 CPU 不是 owner；
preempt_disabled 与 idle 一致；
idle 时 mode=none；irq 模式下 IRQ 关闭。
```

## 4. C 状态、ghost 状态和 simulation relation

### 4.1 C 可观察状态

```text
lock->lock                 : 0 | 1
local preempt state        : 例如 per-task preempt_count/禁用位
local IRQ mask             : irq_disabled
local saved IRQ flags      : irq_saved
```

`spinlock.c` 不保存 owner、mode 或 history。因此需要一个 proof-only 的调用上下文：

```text
holderGhost       : Null | CPU        // 最近成功 exchange 且尚未 release 的 CPU
phase[c]          : idle | spinning_plain | spinning_irq | holding_plain | holding_irq
mode[c]           : none | plain | irq
```

`holderGhost`、`phase` 和 `mode` 是由 API 调用/返回点推导出来的 ghost 状态，不是 C
对象字段。它们可以由一个观察 wrapper 更新，也可以由 Frama-C ghost annotation 表达；
本试点把它们视为证明 instrumentation。

### 4.2 Simulation relation R

定义：

```text
R(C, A) ==
    A.owner = C.holderGhost
    /\ lockword = (C.holderGhost = Null ? 0 : 1)
    /\ A.state[c] =
         holding  if phase[c] in {holding_plain, holding_irq}
         spinning if phase[c] in {spinning_plain, spinning_irq}
         idle     otherwise
    /\ A.mode[c] =
         none  if phase[c] = idle
         plain if phase[c] in {spinning_plain, holding_plain}
         irq   if phase[c] in {spinning_irq, holding_irq}
    /\ A.preempt_disabled[c] = C.preempt_disabled[c]
    /\ A.irq_disabled[c] = C.irq_disabled[c]
    /\ A.irq_saved[c] = C.irq_saved[c]
```

附加约束：

- `holderGhost = c` 当且仅当 `phase[c]` 是 `holding_*`；
- 最多一个 CPU 的 `phase` 是 `holding_*`（由 atomic exchange 保证）；
- `phase[c] = spinning_*` 时 `holderGhost != c`；
- 在 call boundary（API 调用/返回和一次 exchange 的线性化点）解释 R；
- 内部 exchange/store 与 ghost `holder/phase` 更新取同一个线性化点。

## 5. 动作映射

C 函数/步骤到 TLA action 的映射如下：

| C 动作 | TLA action | 说明 |
|---|---|---|
| `kt_spinlock_init`（quiescent） | `Init` | lock=0，所有 CPU idle |
| 空闲时 `kt_spin_lock` 的第一次 exchange 成功 | `LockPlain(c)` | preempt 禁用，owner= c，holding_plain |
| 空闲时 `kt_spin_lock` 的第一次 exchange 失败 | `LockPlain(c)` | owner 非空，spinning_plain |
| `kt_spin_lock` 后续 exchange 失败/`cpu_relax` | stutter | 保持 spinning 和现有 owner |
| `kt_spin_lock` 后续 exchange 成功 | `SpinAcquire(c)` | 从 spinning 变为 holding |
| 空闲时 `kt_spin_lock_irqsave` 的第一次 exchange 成功/失败 | `LockIrq(c)` | 保存 flags、关 IRQ、mode=irq；成功 holding_irq，失败 spinning_irq |
| `kt_spin_lock_irqsave` 内后续 exchange 成功 | `SpinAcquire(c)` | 保持 irq mode |
| `kt_spin_unlock` | `UnlockPlain(c)` | atomic store 0，preempt enable，holding->idle |
| `kt_spin_unlock_irqrestore` | `UnlockIrq(c)` | store 0，preempt enable，恢复 saved IRQ |
| `kt_port_irq_save/restore` 的本地效果 | 随 LockIrq/UnlockIrq | 不直接改变共享 lock word |
| `kt_preempt_disable/enable` 的本地效果 | 随 Lock*/Unlock* | 不直接改变共享 lock word |
| `kt_port_cpu_relax` | stutter | 无锁状态变化 |
| `kt_preempt_enable` 可能触发的 scheduler | stutter（对 spinlock 状态） | scheduler 行为不在本模型内，需独立证明 |

这里使用**call/exchange 级 macro-step**：一次 lock/unlock 调用中，本地 preempt/IRQ
设置、失败的 exchange 和 `cpu_relax` 不改变其他 CPU 可见的 lock word，因此本试点把它们
看作 stutter 或随对应 macro-action 一起处理。这个 macro-step 粒度是当前证明的明确边界；
要做严格到 C statement 的 refinement，需要 Frama-C/ACSL 或将 TLA+ 细化为内部步骤。

## 6. 证明义务

### 6.1 初始化

`kt_spinlock_init` 在 quiescent 状态把 lock word 置 0。所有 CPU phase=idle、holderGhost=
Null，即 `Spinlock.tla` 的 `Init`。

### 6.2 互斥/owner 不变量

设 `E(c)` 是一次成功的 atomic exchange，返回旧值 0，并把 lock word 置 1。由于
exchange 是原子读-改-写：

- 在任意时刻只有一个 CPU 能观察到旧值 0 并把 0 变成 1；
- 在 release store 0 之前，后续 exchange 只能失败；
- 因此成功 exchange 的 CPU 是唯一的 holder，直到它执行 release。

所以：

```text
lockword = 1 <=> holderGhost != Null
holderGhost = c => phase[c] = holding_*
```

保持 TLA 的 `HoldingMatchesOwner` 和“最多一个 holder”。

### 6.3 LockPlain / LockIrq

若本次调用是 idle 后的第一次 exchange：

- 成功：C holder 变为当前 CPU；TLA `LockPlain`/`LockIrq` 的 owner/holding、preempt、
  mode、IRQ save flags 与 C 更新一致；
- 失败：C 保持 spinning；TLA 同样进入 spinning，owner 保持不变；
- 失败后的继续自旋是 stutter；再次 exchange 成功时映射为 `SpinAcquire`。

mode 在第一次 exchange 前由调用者选择/由 phase 推导；`irqsave` 的 `irq_saved` 和
`irq_disabled` 与 TLA 相同。

### 6.4 UnlockPlain / UnlockIrq

只有 holder、且 mode 与释放函数匹配时才允许：

- `kt_spin_unlock` 的 atomic store 0 是 release 线性化点；C preempt enable 是该调用的
  本地尾部效果；对应 `UnlockPlain`；
- `kt_spin_unlock_irqrestore` 在 store 0 后恢复 preempt 和 saved IRQ flags；对应
  `UnlockIrq`；
- 释放后 holderGhost 清空、phase idle，lockword=0。

### 6.5 并发交错

任意两个 CPU 的共享步骤都可按 atomic exchange/store 的线性化点排序；本地
preempt/IRQ 标志不被其他 CPU 直接观察。失败交换和 relax 是 stutter。对任意交错，
上述 case 保持 R，并保持 TLA 的 `HoldingMatchesOwner`、`PreemptInvariant`、
`ModeInvariant` 和类型不变量。

## 7. TCB 和未证明项

本次人工 proof 明确依赖：

1. `kt_atomic_exchange_u32` 是原子 RMW；`kt_atomic_store_release_u32` 是原子 release；
   C11 atomics/内存模型正确；
2. `kt_preempt_disable/enable` 和 IRQ save/restore 的本地语义及 flags 保存正确；
3. 调用者协议：单层锁、无递归、idle 时才 lock、只有 holder 才 unlock、mode 匹配；
4. `kt_preempt_enable` 引发的调度、panel/panic 路径和 `kt_port_cpu_relax` 不改变
   spinlock 抽象状态；
5. 所有 C 步骤/本地 flag 更新都能归入本文定义的一次 macro-step；未对每个 C statement
   做逐条 simulation proof；
6. ghost instrumentation 的 holder/phase/mode 更新与 C 线性化点一致。

缺少的部分：

- Frama-C/ACSL 或逐语句证明；当前 `frama-c-base` 不提供 WP，尚未运行 WP 证明；
- C11 弱内存/编译器和硬件重排的机器检查；
- `kt_preempt_enable` 调度器、IRQ 入口/出口和 context-switch 的证明；
- 多层锁、锁序、fairness/liveness；
- port/asm refinement。

## 8. 结论

在 atomic exchange/store、preempt/IRQ 包装和 ghost instrumentation 的假设下，可以把
`spinlock.c` 的 lock/unlock/irqsave/irqrestore 调用映射到 `Spinlock.tla` 的动作，并
保持其 owner/state/mode/preempt/IRQ 不变量。这个结果是一个**人工 lemma**，用于替换
mutex simulation proof 中“内部 spinlock 未证明”的 TCB 项；它不是完整的、机器检查的
C refinement proof。

下一步候选：

1. 在完整 Frama-C（含 WP）或 opam 环境中把本试点转成 ACSL 契约；
2. 对 waitqueue/rt_mutex 做同样的人工 simulation proof；
3. 将 mutex + spinlock 两个 lemma 组合，明确 mutex proof 的剩余 TCB。
