# CBMC finding: long absolute sleeps are truncated by the tick fallback

状态：**已确认，未修复**。最小 CBMC 反例见同目录
`sleep_until_fallback_harness.c`。

## 位置

```text
kernel/task.c:966-973  kt_task_sleep_until_ns() 的 tick fallback
include/kt/task.h:503  kt_task_sleep_ticks() 要求 ticks < 2^31
include/kt/timer.h:27  kt_timer_tick_reached() 只在半区间内有效
```

fallback 代码：

```c
uint64_t ticks = (deadline_ns - now + KT_TIMER_TICK_PERIOD_NS - 1ULL)
                 / KT_TIMER_TICK_PERIOD_NS;
if (ticks > 0xFFFFFFFFULL)
    ticks = 0xFFFFFFFFULL;
kt_task_sleep_ticks((uint32_t)ticks);
```

## 反例

条件：

```text
now = 0
kt_time_highres_available() = false
kt_timer_oneshot_enabled()  = false
deadline = 0x80000002 * KT_TIMER_TICK_PERIOD_NS  (约 24.86 天)
```

fallback 计算并传给 `kt_task_sleep_ticks()` 的 ticks 是 `0x80000002`，它违反了
`kt_task_sleep_ticks()` 的 `ticks < 2^31` precondition。结果：

```text
wait.deadline_ticks = 0x80000002
kt_timer_tick_reached(1, 0x80000002) == true
```

因此这个 24.86 天的睡眠在下一个 tick 就会被判为到期，而不是等待到 deadline。

CBMC 输出（`make` 不入标准目标，因为这是 expected-failure reproducer）：

```sh
cbmc --function main --unwind 8 --unwinding-assertions \
  --conversion-check --signed-overflow-check --pointer-overflow-check \
  --drop-unused-functions \
  -DKT_CONFIG_ENABLE_BUILTIN_CPU_PORT=0 \
  -DKT_CONFIG_ENABLE_LOG=0 -DKT_CONFIG_ENABLE_LATENCY=0 \
  -I include -I ../ktypes/include \
  verification/bugs/sleep_until_fallback_harness.c \
  verification/cbmc/task_stubs.c kernel/task.c
```

实际结果：

```text
[check_programmed_deadline.assertion.3] ... fallback respects the half-range tick contract: FAILURE
[check_programmed_deadline.assertion.4] ... long absolute sleep is not reached after one tick: FAILURE
VERIFICATION FAILED
```

## 为什么之前没发现

`docs/review/commit-audit.md` 的 residual note 认为 2^31 tick 以上的睡眠“没有当前
调用者”。但 `kt_task_sleep_until_ns()` 的 tick fallback 正是这样的调用者：它接受
任意 `uint64_t` 绝对 deadline，却没有分块，而是把可能超过 2^31 的 ticks 直接传给
`kt_task_sleep_ticks()`。

## 影响

- 在周期定时器/无 one-shot/无高精度计数器 fallback 路径上，绝对睡眠超过约
  24.86 天时会提前一个 tick 返回；
- 这不是“只对非法 tick 值”的问题：`kt_task_sleep_until_ns()` 的绝对 deadline API
  没有这个上限，内部却把它转成了越过半区间的 tick 值；
- 同一行的 `deadline_ns - now + period - 1` 在 `deadline - now` 接近
  `UINT64_MAX` 时还会发生 uint64 溢出，使 ceil 结果错误（CBMC 用
  `deadline = UINT64_MAX` 时观察到 `wait.deadline_ticks = 1`）。

## 修复方向

fallback 不能把任意绝对 deadline 压缩成一次 tick sleep：

1. 将剩余时间按小于 `2^31` 的 chunk 循环睡眠，每次唤醒后重新计算剩余时间；
2. ceil 计算改为 `delta / period + (delta % period != 0)`，避免 `delta + period - 1`
   溢出；
3. 保证每次调用 `kt_task_sleep_ticks()` 的 ticks 都在半区间内，直到
   `kt_time_now_ns() >= deadline_ns`。

在修复前，这个 harness 应当作为 bug 证据保留，不应改成 PASS。
