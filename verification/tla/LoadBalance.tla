--------------------------- MODULE LoadBalance ---------------------------
EXTENDS Naturals, FiniteSets

CPUs == {1, 2}
Tasks == {1, 2, 3, 4}
RTasks == {3}
HrtimerTasks == {4}
FairTasks == {1, 2}

IsRt(t) == t \in RTasks
IsHrtimer(t) == t \in HrtimerTasks
Origin(t) == IF t \in FairTasks THEN 1 ELSE 2

VARIABLES taskCpu, pinned, pinCpu, taskState

vars == <<taskCpu, pinned, pinCpu, taskState>>

TypeOK ==
    /\ taskCpu \in [Tasks -> CPUs]
    /\ pinned \in [Tasks -> BOOLEAN]
    /\ pinCpu \in [Tasks -> CPUs]
    /\ taskState \in [Tasks -> {"ready", "blocked"}]

PinnedAffinity ==
    \A t \in Tasks : pinned[t] => taskCpu[t] = pinCpu[t]

RTAffinity ==
    \A t \in Tasks : IsRt(t) => taskCpu[t] = Origin(t)

HrtimerAffinity ==
    \A t \in Tasks : IsHrtimer(t) => taskCpu[t] = Origin(t)

FairLoad(c) ==
    Cardinality({t \in Tasks : taskCpu[t] = c /\ taskState[t] = "ready" /\ ~IsRt(t)})

Init ==
    /\ taskCpu = [t \in Tasks |-> IF t \in {1, 2} THEN 1 ELSE 2]
    /\ pinned = [t \in Tasks |-> t = 2]
    /\ pinCpu = [t \in Tasks |-> IF t \in {1, 2} THEN 1 ELSE 2]
    /\ taskState = [t \in Tasks |-> IF t = 4 THEN "blocked" ELSE "ready"]

(* Explicit affinity migration. RT, pinned, and hrtimer-blocked tasks do not
   migrate; blocked tick-sleep tasks remain in the blocked state. *)
Migrate(t, c) ==
    /\ c \in CPUs
    /\ c /= taskCpu[t]
    /\ taskState[t] \in {"ready", "blocked"}
    /\ ~pinned[t]
    /\ ~IsRt(t)
    /\ ~IsHrtimer(t)
    /\ taskCpu' = [taskCpu EXCEPT ![t] = c]
    /\ UNCHANGED <<pinned, pinCpu, taskState>>

(* Choose the least-loaded online CPU with the lower-index tie break, as
   kt_sched_choose_cpu_unpinned() does. *)
ChooseCPU(t, c) ==
    /\ t \in FairTasks
    /\ taskState[t] = "ready"
    /\ ~pinned[t]
    /\ ~IsHrtimer(t)
    /\ c \in CPUs
    /\ c /= taskCpu[t]
    /\ \A d \in CPUs :
         FairLoad(c) < FairLoad(d) \/
         (FairLoad(c) = FairLoad(d) /\ c <= d)
    /\ taskCpu' = [taskCpu EXCEPT ![t] = c]
    /\ UNCHANGED <<pinned, pinCpu, taskState>>

(* Idle-pull balance: an idle CPU takes one unpinned ready fair task from a
   source with at least two fair-ready tasks. The model uses FairLoad(local)=0
   as the idle-CPU abstraction. *)
BalanceIdle(local, source, t) ==
    /\ local \in CPUs
    /\ source \in CPUs
    /\ local /= source
    /\ FairLoad(local) = 0
    /\ FairLoad(source) >= 2
    /\ taskCpu[t] = source
    /\ taskState[t] = "ready"
    /\ ~pinned[t]
    /\ ~IsRt(t)
    /\ ~IsHrtimer(t)
    /\ taskCpu' = [taskCpu EXCEPT ![t] = local]
    /\ UNCHANGED <<pinned, pinCpu, taskState>>

Pin(t) ==
    /\ ~pinned[t]
    /\ pinned' = [pinned EXCEPT ![t] = TRUE]
    /\ pinCpu' = [pinCpu EXCEPT ![t] = taskCpu[t]]
    /\ UNCHANGED <<taskCpu, taskState>>

Unpin(t) ==
    /\ pinned[t]
    /\ pinned' = [pinned EXCEPT ![t] = FALSE]
    /\ UNCHANGED <<taskCpu, pinCpu, taskState>>

Block(t) ==
    /\ taskState[t] = "ready"
    /\ taskState' = [taskState EXCEPT ![t] = "blocked"]
    /\ UNCHANGED <<taskCpu, pinned, pinCpu>>

Wake(t) ==
    /\ taskState[t] = "blocked"
    /\ taskState' = [taskState EXCEPT ![t] = "ready"]
    /\ UNCHANGED <<taskCpu, pinned, pinCpu>>

Next ==
    \/ \E t \in Tasks : \E c \in CPUs : Migrate(t, c)
    \/ \E t \in FairTasks : \E c \in CPUs : ChooseCPU(t, c)
    \/ \E l \in CPUs : \E s \in CPUs : \E t \in Tasks : BalanceIdle(l, s, t)
    \/ \E t \in Tasks : Pin(t)
    \/ \E t \in Tasks : Unpin(t)
    \/ \E t \in Tasks : Block(t)
    \/ \E t \in Tasks : Wake(t)

Spec == Init /\ [][Next]_vars

=============================================================================
