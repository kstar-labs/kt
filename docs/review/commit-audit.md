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

## Confirmed defect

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

## Suspected races to verify

These were found by lock/lifetime inspection and are not yet reproduced by a
dedicated test. They must be confirmed or ruled out before this audit closes.

1. **Affinity guard TOCTOU (`task_set_affinity`)**:
   `task_sched_is_rt()` and `rt_mutex_task_is_waiting()` are checked before
   the source/target `rq_lock`s are taken and are not rechecked under them. A
   fair task can be PI-boosted to effective RT or become an rt_mutex waiter
   between the check and migration, allowing an RT/waiting task to be moved.
   The unpin branch has the same issue.
2. **`sched_set_pi_boost` affinity race**: the task's CPU is read before its
   `rq_lock` is taken. If the READY task is migrated concurrently, the boost
   modifies/dequeues on the old CPU (or operates without the new CPU's lock).
   A validate-under-`rq_lock`/retry is needed.
3. **`task_set_weight` affinity race**: affinity is read before taking the
   CPU's `rq_lock`; a concurrent migration can make the weight update use the
   wrong CPU's lock.

## Test growth

Baseline: 28 QEMU starts and 74 distinct static pass markers.

Added so far:

- `make test-review-timeout` at SMP=2/4: one new pass marker and an
  adversarial tick-domain/migration scenario, with the BSP timer delay so the
  failure is deterministic rather than timing-dependent.
- The test currently targets exactly the bug in F1; it is expected to fail on
  the pre-fix tree and pass after `a697946`.

Remaining: add independent adversarial tests per commit batch until the new
suite provides roughly twice the baseline scenario/assertion coverage.

## Existing test suite note

`docs/review/` is not a phase log. It records this audit so each batch can be
resumed without relying on model context.
