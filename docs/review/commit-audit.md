# Commit review and doubled-test audit

- Status: **complete** (review scope `420b141..ad05b0b`, 19 commits)
- Baseline before this audit: 28/28 clean QEMU regression, 74 distinct static
  `TEST PASS` markers in the existing selftests
- Final state: 42/42 clean QEMU boots (28 baseline + 14 review), 148 distinct
  static review-suite markers in source (74 added, 2.0x the baseline), 152
  distinct markers observed in the serial logs after `%s` format expansion
- Method: read each commit diff and the current source against its ADR/README
  contract, then add independent adversarial tests in `tests/review_*` and
  record every confirmed or suspected defect here. Confirmed defects got a
  focused fix commit and, where a deterministic scenario was possible, a
  regression test.

## Batch plan

| Batch | Commits | Focus | Status |
|---|---|---|---|
| 1 | `420b141..244dbb0` | boot, IDT, LAPIC, APs, task switch, scheduler, list | reviewed |
| 2 | `bcbd225..1c1a8c0` | timer preemption, spinlocks, wait queues, mutex | reviewed |
| 3 | `544d324..c2b7f8a` | SMP run queues, fair class, affinity, migration | reviewed |
| 4 | `a74dc58..356bf9c` | TSC/hrtimer, RT class, wakeup preemption, rt_mutex PI | reviewed |
| 5 | `6631da0..ad05b0b` | task-state grouping and lifecycle/exit/join | reviewed |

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
  passes on SMP=2 and SMP=4. The explicit-migration, wake-placement and
  timeout-expiry scenarios are all covered now.

### F2. Affinity guard TOCTOU (`task_set_affinity`)

- `task_sched_is_rt()` and `rt_mutex_task_is_waiting()` were checked before
  the source/target `rq_lock`s and were not rechecked under them. A fair task
  could be PI-boosted to effective RT or become an rt_mutex waiter between the
  check and migration, allowing an RT/waiting task to be moved. The unpin and
  re-pin branches had the same issue.
- Fix: `pi.waiting` is now an atomic mirror of `pi.blocked_on`, published by
  `rt_mutex_lock()`/`rt_mutex_unlock()`; `task_set_affinity()` rechecks
  NEW/DEAD, effective RT, and the waiting mirror under the source rq_lock or
  the two-CPU rq_lock pair on every branch. The lockless check needs no PI lock
  while holding rq_lock, preserving the existing PI -> rq lock order.
- Test: F2-F5 fixes are in `5bc1fed`; the static guard contract and the
  `pi.waiting` mirror are covered by `make test-review-affinity`.

### F3. `sched_set_pi_boost` affinity race

- The task's CPU was read before taking its `rq_lock`. A READY task could be
  migrated concurrently, so the boost would modify/dequeue on the old CPU (or
  operate without the new CPU's lock).
- Fix: a `sched_lock_task_cpu()` helper now retries until the locked CPU is
  still the task's recorded affinity. `sched_set_pi_boost()` and
  `task_set_weight()` use it.

### F4. `task_set_weight` affinity race

- Affinity was read before taking the CPU's `rq_lock`, so a concurrent
  migration could make the weight update use the wrong CPU's lock.
- Fix: the same helper plus a final NEW/DEAD and fair-class check under the
  rq_lock.

### F5. `sched_unblock` wake-placement race with PI

- The wake target was selected while the task was fair, then two rq_locks were
  taken. A concurrent PI boost could make the task effective RT before the
  locks were acquired, yet the wake-placement branch could still move it to
  the chosen target.
- Fix: the post-lock fallback condition now also includes
  `task_sched_is_rt(task)`, so a concurrently boosted task wakes on its
  existing CPU.

### F6. `sched_enqueue` did not revalidate its unlocked target choice

- `sched_enqueue()` chosen CPU from an unlocked `pinned`/`affinity`/class
  read, then locked only the target. A READY-not-yet-queued task could be
  re-pinned or migrated by `task_set_affinity()` between those points; the
  enqueue then either panicked with
  `sched_enqueue: pinned task %u moved unexpectedly` or overwrote the chosen
  affinity. This requires the task pointer to be shared before first enqueue,
  but the API allows that (a caller may create a task and configure affinity
  before handing it to `sched_enqueue()`).
- Fix: commit `fd884b8`; the enqueue loop now validates the source CPU, locks
  the source/target pair, rechecks affinity, state, `on_cpu`/`on_rq`, pin and
  effective-RT consistency under the locks, and retries on concurrent changes.
  `tests/review_races_selftest.c` exercises the READY-not-queued path under a
  concurrent affinity hammer. No deterministic pre-fix panic was observed for
  this particular race (the repro is timing-dependent); the fix follows the
  state-machine guard directly.

### F7. `sched_unblock` silently dropped a wake when affinity changed

- The waiter had already been removed from its wait structure (or had already
  been handed an rt_mutex) when `sched_unblock()` began. It read the source CPU,
  selected an unpinned wake target, then took the rq locks. If another CPU
  changed the waiter's affinity in that interval, the function returned
  without waking it. The waiter was still BLOCKED, its wait-list node was
  gone, and the wake was unrecoverable. For rt_mutex the ownership handoff had
  already cleared `pi.waiting`, so F2's migration guard did not cover this
  interval either.
- Repro: `make test-review-races SMP=8` against the pre-fix scheduler
  (`fab2e59`) with the final race test failed with
  `PANIC: review-races: wake was lost after concurrent migration`. The same
  test passed at SMP=4 in that one pre-fix attempt; the race is timing-dependent,
  and the SMP=8 failure is the confirmed runtime reproduction for F7.
- Fix: commit `fd884b8`; `sched_unblock()` retries source/target selection and
  lock acquisition while the task is still BLOCKED, and returns only if it is
  already awake or the retry eventually lands on the stable affinity. The
  wake-placement path remains for unpinned fair waiters.

### F8. PI boost could miss required preemption during a switch-out window

- `sched_schedule()` clears the outgoing task's `on_cpu`/sets `switching_out`
  under `rq_lock`, releases that lock, and only then publishes
  `cpu->current = next`. A remote `sched_set_pi_boost()` in that window could
  see the outgoing task as current and conclude that a newly boosted READY RT
  task need not preempt, while the actually selected `next` task was RT40
  FIFO and T was boosted above it. The CPU then failed to set `need_resched`
  or kick, potentially starving T and any rt_mutex waiter behind it.
- Fix: commit `fd884b8`; `sched_ready_preempts_current_locked()` now treats a
  switching-out / not-currently-`on_cpu` `cpu->current` as preemptible by an
  RT task. This is conservative during the tiny window but prevents a missed
  preemption. Also covered by a READY fair owner boost/requeue test
  (`review-rtmutex-ready-requeue`) for the normal PI requeue path.

## Verification

- F1 regression is deterministic: the old code reported `remaining=700` for
  `timeout=200`; the fixed tree reports the target-CPU-domain remaining time.
- F7 was reproduced against the pre-fix scheduler at SMP=8 as described above.
  After the fix, `make test-review-races` passed 5 consecutive runs at SMP=4
  and 5 at SMP=8.
- F2-F6 and F8 are confirmed by the lock/state-transition analysis and the
  resulting guard contract; F6 and F8 did not have deterministic runtime
  reproductions. The race test is an adversarial stress, not a proof of
  scheduler coverage.
- Full clean final regression after all code and test changes:
  - Baseline: `test-phase7` (10), `test-matrix` (3), `test-phase2` through
    `test-phase6` (5), `test-perf` SMP=1/4 (2), `test-rt` (6),
    `test-task-exit-matrix` (2) = 28 boots.
  - Review: `test-review` = 14 boots (units/core/timebase/wait/fair/rt SMP=1;
    affinity and timeout SMP=2/4; lifecycle and races SMP=4/8).
  - **42/42 QEMU boots passed**, no `PANIC:` in any serial log.
  - Static review-suite markers in source: **148** (baseline 74 + 74 new).
    Serial logs contain **152** distinct instantiated markers because the
    baseline's `%s` format markers produce several concrete `perf`/`rt-perf`
    markers.
- Targeted checks after the F2-F5 fixes also passed: `test-rt-mutex`,
  `test-rt-mutex-smp`, `test-rt-wake`, `test-rt-order`, `test-rt-perf`,
  `test-affinity`, `test-smp`, `test-phase6`, `test-task-exit`,
  `test-balance-stress`, and `test-perf`.

## Test growth

Baseline: 28 QEMU starts and 74 distinct static pass markers.

Added review suites (marker counts include each suite's completion marker):

| Target | Recommended SMP | New markers |
|---|---:|---:|
| `test-review-units` | 1 | 13 |
| `test-review-core` | 1 | 7 |
| `test-review-timebase` | 1 | 9 |
| `test-review-wait` | 1 | 10 |
| `test-review-fair` | 1 | 4 |
| `test-review-rt` | 1 | 8 |
| `test-review-affinity` | 2/4 | 9 |
| `test-review-timeout` | 2/4 | 4 |
| `test-review-lifecycle` | 4/8 | 7 |
| `test-review-races` | 4/8 | 3 |
| **Total** | | **74** |

The aggregate `make test-review` runs those 14 chosen QEMU boots. Review
coverage includes the original review targets plus later additions for unit
helpers, preemption/trap/console behavior, affinity pre-enqueue, weight
bounds, single-waiter signaling, status extremes, same-deadline hrtimers, PI
owner requeue, timeout expiry after migration, and scheduler race stress.

## Residual notes (not confirmed defects)

- A reviewer found no additional correctness defects in the TSC/hrtimer
  paths. Remaining assumptions: `timer_tick_reached()` compares 32-bit ticks
  over the half range, so sleeps above 2^31 ticks are out of contract (no
  current caller); heterogeneous CPUID TSC-deadline support is not handled per
  CPU; the timebase assumes invariant/synchronized TSC on the target.
- The lifecycle reviewer found the pool/claim/reap/stack-canary sequencing
  sound. Two lower-confidence notes: `task_create_rt_on()` changes policy/class
  after releasing `task_pool_lock` (not reachable for conforming callers), and
  `task_exit()` reads `pi.held_locks` without the PI lock (benign because only
  the current owner mutates it).
- The review fixes do not add new scheduler features; the pre-existing
  limitations listed in `docs/DEVELOPMENT.md` remain.

## Review commits

The main review commits after the reviewed baseline are:

- `a697946` F1 fix; `78188ae` timeout regression test.
- `5bc1fed` F2-F5 fixes and affinity guard tests.
- `fd884b8` F6-F8 fixes and scheduler race stress test.
- `1a51ec0`, `899fa17`, `e7c518b`, `2103e6f` expanded review suites to the
  doubled static marker count; `c5f4e99` added the `test-review` aggregate.
- The individual suite commits are the history between `a697946` and
  `2103e6f`; `git log --oneline 420b141..HEAD -- tests/review_*` shows them.

`docs/review/` is not a phase log. It records this audit so each batch can be
resumed without relying on model context.
