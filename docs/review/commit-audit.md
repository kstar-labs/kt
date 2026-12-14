# Commit review and doubled-test audit

- Status: **in progress** (review goal active)
- Scope: `task-lab` history, commits `420b141..ad05b0b` (19 commits)
- Baseline before this audit: 28/28 clean QEMU regression, 74 distinct static
  `TEST PASS` markers in the existing selftests
- Method: read each commit diff and the current source against its ADR/README
  contract, then add independent adversarial tests in `tests/review_*` and
  record every confirmed or suspected defect here. Confirmed defects get a
  regression test and a focused fix commit.

## Batch plan

| Batch | Commits | Focus | Status |
|---|---|---|---|
| 1 | `420b141..244dbb0` | boot, IDT, LAPIC, APs, task switch, scheduler, list | in progress |
| 2 | `bcbd225..1c1a8c0` | timer preemption, spinlocks, wait queues, mutex | in progress |
| 3 | `544d324..c2b7f8a` | SMP run queues, fair class, affinity, migration | in progress |
| 4 | `a74dc58..356bf9c` | TSC/hrtimer, RT class, wakeup preemption, rt_mutex PI | pending |
| 5 | `6631da0..ad05b0b` | task-state grouping and lifecycle/exit/join | pending |

## Confirmed defects

### F1. Timed waiters keep an old-CPU deadline after migration

- Affected paths: `wait_queue_wait()`, `task_sleep_ticks()`,
  `task_sleep_until_ns()`.
- Repro: SMP=2 review test `test-review-timeout` delays BSP timer startup by
  500 ms so CPU1's tick domain is ~501 ticks ahead, blocks a timed waitqueue
  waiter on CPU1, migrates it to CPU0 with `task_set_affinity()`, wakes it with
  a false condition, and lets it re-enter the wait. Before the fix the new
  CPU0 sleepq received CPU1's old absolute deadline, producing
  `remaining=700` for a `timeout=200`; the test panicked.
- Root cause: `wait_queue_wait()` kept `cpu` and the absolute `deadline` from
  the original CPU across `task_block()`. `task_set_affinity()` rebased only
  `task->wait.deadline_ticks`; an early false wake makes the loop re-insert
  its local copy. The tick/hi-res sleep cleanup paths likewise used a captured
  `cpu` pointer after wake.
- Fix: commit `a697946` (`sched: preserve wait timeout across CPU migration`):
  detect the CPU change after `task_block()`, convert the remaining time into
  the new CPU's tick domain, and re-read `this_cpu()` for sleep cleanup.
- Regression: `tests/review_timeout_selftest.c` + `make test-review-timeout`;
  passes on SMP=2 and SMP=4, five consecutive SMP=2 runs and ten SMP=4 stress
  runs. Targeted regressions for waitqueue, affinity, SMP, perf, and task
  lifecycle also pass.

## Confirmed lock-order/state races (fixed)

These were derived from the lock and state-transition analysis of the
reviewed code, not from a forced timer interleaving.  Each has a concrete
schedule that violates the documented guard; the final tree now validates the
guard under the rq_lock instead of trusting the unlocked entry check.

### F2. Affinity guard TOCTOU (`task_set_affinity`)
   `task_sched_is_rt()` and `rt_mutex_task_is_waiting()` were checked before
   the source/target `rq_lock`s and were not rechecked under them.  A fair
   task could be PI-boosted to effective RT or become an rt_mutex waiter
   between the check and migration, allowing an RT/waiting task to be moved.
   The unpin and re-pin branches had the same issue.
   *Fix:* `pi.waiting` is now an atomic mirror of `pi.blocked_on`, published
   by `rt_mutex_lock()`/`rt_mutex_unlock()`.  `task_set_affinity()` rechecks
   NEW/DEAD, effective RT, and the waiting mirror under the source rq_lock or
   the two-CPU rq_lock pair on every branch.  The lockless check needs no PI
   lock while holding rq_lock, preserving the existing PI -> rq lock order.
### F3. `sched_set_pi_boost` affinity race
   the task's CPU was read before taking its `rq_lock`.  A READY task could
   be migrated concurrently, so the boost would modify/dequeue on the old CPU
   (or operate without the new CPU's lock).
   *Fix:* a `sched_lock_task_cpu()` helper now retries until the locked CPU
   is still the task's recorded affinity.  `sched_set_pi_boost()` and
   `task_set_weight()` use it; `task_set_affinity()` already retries its
   own checked branches.
### F4. `task_set_weight` affinity race
   affinity was read before taking the CPU's `rq_lock`, so a concurrent
   migration could make the weight update use the wrong CPU's lock.
   *Fix:* the same helper plus a final NEW/DEAD and fair-class check under
   the rq_lock.
### F5. `sched_unblock` wake-placement race with PI
   the wake target was selected while the task was fair, then two rq_locks
   were taken.  A concurrent PI boost could make the task effective RT before
   the locks were acquired, yet the wake-placement branch could still move
   it to the chosen target.  *Fix:* the post-lock fallback condition now also
   includes `task_sched_is_rt(task)`, so a concurrently boosted task wakes on
   its existing CPU.

## Verification for the fixed races

- `make test-review-affinity SMP=2` and `SMP=4` pass.
- Targeted regressions after the race fixes pass: `test-rt-mutex SMP=1`,
  `test-rt-mutex-smp SMP=4`, `test-rt-wake`, `test-rt-order`, `test-rt-perf`,
  `test-affinity SMP=2`, `test-smp SMP=4`, `test-phase6`, `test-task-exit
  SMP=4`, `test-balance-stress SMP=4`, `test-review-timeout SMP=2`, and
  `test-perf SMP=1`.
- The fixed races are not claimed to be deterministically reproduced; the new
  affinity test covers the static guard contract and the `pi.waiting` mirror.
  A full clean 28-boot regression is still required before the audit closes.

## Test growth

Baseline: 28 QEMU starts and 74 distinct static pass markers.

Added so far:

- `make test-review-timeout` at SMP=2/4: two new pass markers, covering both
  explicit `task_set_affinity()` migration and unpin + wake-placement
  migration of a timed waiter, with the BSP timer delay so the F1 failure is
  deterministic rather than timing-dependent.
- `make test-review-affinity` at SMP=2/4: seven new pass markers covering
  idle, base-RT, rt_mutex waiter, PI-boosted owner, hi-res sleeper, DEAD and
  NEW affinity/weight guards.
- Current review-specific test growth: 9 new distinct pass markers, on top of
  the 74-marker baseline.  The fix and test commits are `a697946`, `78188ae`,
  and `5bc1fed`.

Remaining: add independent adversarial tests per commit batch until the new
suite provides roughly twice the baseline scenario/assertion coverage.

## Existing test suite note

`docs/review/` is not a phase log. It records this audit so each batch can be
resumed without relying on model context.
