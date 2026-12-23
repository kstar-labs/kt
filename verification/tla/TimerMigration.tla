--------------------------- MODULE TimerMigration ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS CPUs, Tasks, MaxTime

ASSUME MaxTime > 0

(* Per-CPU tick counters have independent origins. CPU 1 starts at offset 0,
   CPU 2 at offset 2, etc. A local deadline in CPU c's tick domain equals the
   global wake tick plus Offset(c). *)
Offset(c) == (c - 1) * 2
MaxLocal == MaxTime + 2

VARIABLES now, taskCpu, taskAbs, taskDeadline,
          taskWaiting, taskHrtimer, taskOriginCpu

vars == <<now, taskCpu, taskAbs, taskDeadline,
          taskWaiting, taskHrtimer, taskOriginCpu>>

TypeOK ==
    /\ now \in 0..MaxTime
    /\ taskCpu \in [Tasks -> CPUs]
    /\ taskAbs \in [Tasks -> 0..MaxTime]
    /\ taskDeadline \in [Tasks -> 0..MaxLocal]
    /\ taskWaiting \in [Tasks -> BOOLEAN]
    /\ taskHrtimer \in [Tasks -> BOOLEAN]
    /\ taskOriginCpu \in [Tasks -> CPUs]

(* The local tick deadline is exactly the absolute wake time translated into
   the current CPU's tick domain. This is the rebase invariant. *)
DeadlineMapping ==
    \A t \in Tasks :
        taskWaiting[t] => taskDeadline[t] = taskAbs[t] + Offset(taskCpu[t])

NoEarlyExpiry ==
    \A t \in Tasks :
        (~taskWaiting[t] /\ taskAbs[t] # 0) => now >= taskAbs[t]

WaitingDeadlinePositive ==
    \A t \in Tasks : taskWaiting[t] => taskAbs[t] > 0

(* hrtimer tasks are pinned until wakeup; tick-deadline tasks are rebased when
   migrated. *)
HrtimerPinned ==
    \A t \in Tasks :
        (taskWaiting[t] /\ taskHrtimer[t]) => taskCpu[t] = taskOriginCpu[t]

Init ==
    /\ now = 0
    /\ taskCpu = [t \in Tasks |-> 1]
    /\ taskAbs = [t \in Tasks |-> 0]
    /\ taskDeadline = [t \in Tasks |-> 0]
    /\ taskWaiting = [t \in Tasks |-> FALSE]
    /\ taskHrtimer = [t \in Tasks |-> FALSE]
    /\ taskOriginCpu = [t \in Tasks |-> 1]

Advance ==
    /\ now < MaxTime
    /\ \E t \in (now + 1)..MaxTime : now' = t
    /\ UNCHANGED <<taskCpu, taskAbs, taskDeadline,
                   taskWaiting, taskHrtimer, taskOriginCpu>>

SetTimer(t, c, abs) ==
    /\ ~taskWaiting[t]
    /\ c \in CPUs
    /\ now < abs
    /\ abs <= MaxTime
    /\ taskWaiting' = [taskWaiting EXCEPT ![t] = TRUE]
    /\ taskHrtimer' = [taskHrtimer EXCEPT ![t] = FALSE]
    /\ taskCpu' = [taskCpu EXCEPT ![t] = c]
    /\ taskAbs' = [taskAbs EXCEPT ![t] = abs]
    /\ taskDeadline' = [taskDeadline EXCEPT ![t] = abs + Offset(c)]
    /\ taskOriginCpu' = [taskOriginCpu EXCEPT ![t] = c]
    /\ UNCHANGED now

SetHrtimer(t, c, abs) ==
    /\ ~taskWaiting[t]
    /\ c \in CPUs
    /\ now < abs
    /\ abs <= MaxTime
    /\ taskWaiting' = [taskWaiting EXCEPT ![t] = TRUE]
    /\ taskHrtimer' = [taskHrtimer EXCEPT ![t] = TRUE]
    /\ taskCpu' = [taskCpu EXCEPT ![t] = c]
    /\ taskAbs' = [taskAbs EXCEPT ![t] = abs]
    /\ taskDeadline' = [taskDeadline EXCEPT ![t] = abs + Offset(c)]
    /\ taskOriginCpu' = [taskOriginCpu EXCEPT ![t] = c]
    /\ UNCHANGED now

Expire(t) ==
    /\ taskWaiting[t]
    /\ taskAbs[t] <= now
    /\ taskWaiting' = [taskWaiting EXCEPT ![t] = FALSE]
    /\ UNCHANGED <<now, taskCpu, taskAbs, taskDeadline,
                   taskHrtimer, taskOriginCpu>>

Cancel(t) ==
    /\ taskWaiting[t]
    /\ taskWaiting' = [taskWaiting EXCEPT ![t] = FALSE]
    /\ taskHrtimer' = [taskHrtimer EXCEPT ![t] = FALSE]
    /\ taskAbs' = [taskAbs EXCEPT ![t] = 0]
    /\ taskDeadline' = [taskDeadline EXCEPT ![t] = 0]
    /\ UNCHANGED <<now, taskCpu, taskOriginCpu>>

(* Migrate a waiting tick-deadline task. source_now = now + Offset(source),
   remaining = oldLocalDeadline - source_now, and newLocalDeadline =
   target_now + remaining = absDeadline + Offset(target). *)
Migrate(t, target) ==
    /\ taskWaiting[t]
    /\ ~taskHrtimer[t]
    /\ target \in CPUs
    /\ target /= taskCpu[t]
    /\ taskCpu' = [taskCpu EXCEPT ![t] = target]
    /\ taskDeadline' = [taskDeadline EXCEPT ![t] = taskAbs[t] + Offset(target)]
    /\ UNCHANGED <<now, taskAbs, taskWaiting, taskHrtimer, taskOriginCpu>>

Next ==
    \/ Advance
    \/ \E t \in Tasks : \E c \in CPUs : \E d \in (now + 1)..MaxTime :
         SetTimer(t, c, d)
    \/ \E t \in Tasks : \E c \in CPUs : \E d \in (now + 1)..MaxTime :
         SetHrtimer(t, c, d)
    \/ \E t \in Tasks : Expire(t)
    \/ \E t \in Tasks : Cancel(t)
    \/ \E t \in Tasks : \E c \in CPUs : Migrate(t, c)

Spec == Init /\ [][Next]_vars

=============================================================================
