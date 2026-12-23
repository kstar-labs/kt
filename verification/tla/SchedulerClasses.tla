--------------------------- MODULE SchedulerClasses ---------------------------
EXTENDS Naturals, FiniteSets

Null == 0

RTasks == {1, 2}
FairTasks == {3, 4}
IdleTask == 5
AllTasks == RTasks \cup FairTasks \cup {IdleTask}

ClassOf(t) ==
    IF t \in RTasks THEN "rt"
    ELSE IF t \in FairTasks THEN "fair"
    ELSE "idle"

PrioOf(t) == IF t = 1 THEN 10 ELSE 20
PolicyOf(t) == IF t = 1 THEN "fifo" ELSE "rr"
WeightOf(t) == IF t = 3 THEN 1 ELSE 2

VMax == 6
SliceMax == 2

VARIABLES ready, blocked, current, vruntime, slice

vars == <<ready, blocked, current, vruntime, slice>>

ReadyRT == ready \cap RTasks
ReadyFair == ready \cap FairTasks

TypeOK ==
    /\ ready \subseteq AllTasks
    /\ blocked \subseteq AllTasks
    /\ current \in {Null} \cup AllTasks
    /\ vruntime \in [FairTasks -> 0..VMax]
    /\ slice \in [RTasks -> 0..SliceMax]

ReadyBlockedDisjoint ==
    ready \cap blocked = {}

CurrentNotReadyBlocked ==
    IF current = Null
    THEN TRUE
    ELSE (current \notin ready /\ current \notin blocked)

IdleNotReadyBlocked ==
    IdleTask \notin ready /\ IdleTask \notin blocked

(* Class priority: RT can coexist with fair tasks, but a fair current excludes
   all ready RT work, and an idle current excludes all ready RT/fair work. *)
ClassPriority ==
    /\ (current \in FairTasks => ReadyRT = {})
    /\ (current = IdleTask => ReadyRT = {} /\ ReadyFair = {})

RTPriority ==
    current \in RTasks =>
        \A u \in ReadyRT : PrioOf(current) >= PrioOf(u)

FairMin ==
    current \in FairTasks =>
        \A u \in ReadyFair : vruntime[current] <= vruntime[u]

Init ==
    /\ ready = {1, 2, 3, 4}
    /\ blocked = {}
    /\ current = Null
    /\ vruntime = [t \in FairTasks |-> 0]
    /\ slice = [t \in RTasks |-> IF t = 2 THEN SliceMax ELSE 0]

PickRT(t) ==
    /\ current = Null
    /\ t \in ReadyRT
    /\ \A u \in ReadyRT : PrioOf(t) >= PrioOf(u)
    /\ ready' = ready \ {t}
    /\ current' = t
    /\ slice' = [slice EXCEPT ![t] =
        IF PolicyOf(t) = "rr" /\ slice[t] = 0 THEN SliceMax ELSE slice[t]]
    /\ UNCHANGED <<blocked, vruntime>>

PickFair(t) ==
    /\ current = Null
    /\ ReadyRT = {}
    /\ t \in ReadyFair
    /\ \A u \in ReadyFair : vruntime[t] <= vruntime[u]
    /\ ready' = ready \ {t}
    /\ current' = t
    /\ UNCHANGED <<blocked, vruntime, slice>>

PickIdle ==
    /\ current = Null
    /\ ReadyRT = {} /\ ReadyFair = {}
    /\ current' = IdleTask
    /\ UNCHANGED <<ready, blocked, vruntime, slice>>

(* Simplification: a fair task is scheduled again after each tick, so the
   current task's vruntime cannot fall out of the FairMin invariant while it
   is still current. The scheduler may immediately re-pick the same task. *)
TickFair ==
    /\ current \in FairTasks
    /\ ready' = ready \cup {current}
    /\ current' = Null
    /\ vruntime' = [vruntime EXCEPT ![current] =
        IF vruntime[current] + (IF WeightOf(current) = 1 THEN 2 ELSE 1) > VMax
        THEN VMax
        ELSE vruntime[current] + (IF WeightOf(current) = 1 THEN 2 ELSE 1)]
    /\ UNCHANGED <<blocked, slice>>

TickRRNotExpire ==
    /\ current \in RTasks
    /\ PolicyOf(current) = "rr"
    /\ slice[current] > 1
    /\ slice' = [slice EXCEPT ![current] = slice[current] - 1]
    /\ UNCHANGED <<ready, blocked, current, vruntime>>

TickRRExpire ==
    /\ current \in RTasks
    /\ PolicyOf(current) = "rr"
    /\ slice[current] = 1
    /\ slice' = [slice EXCEPT ![current] = 0]
    /\ ready' = ready \cup {current}
    /\ current' = Null
    /\ UNCHANGED <<blocked, vruntime>>

YieldCurrent ==
    /\ current /= Null /\ current /= IdleTask
    /\ ready' = ready \cup {current}
    /\ current' = Null
    /\ UNCHANGED <<blocked, vruntime, slice>>

BlockCurrent ==
    /\ current /= Null /\ current /= IdleTask
    /\ blocked' = blocked \cup {current}
    /\ current' = Null
    /\ UNCHANGED <<ready, vruntime, slice>>

Wake(t) ==
    /\ t \in blocked
    /\ current = Null
    /\ blocked' = blocked \ {t}
    /\ ready' = ready \cup {t}
    /\ UNCHANGED <<current, vruntime, slice>>

LeaveIdle ==
    /\ current = IdleTask
    /\ current' = Null
    /\ UNCHANGED <<ready, blocked, vruntime, slice>>

Next ==
    \/ \E t \in RTasks : PickRT(t)
    \/ \E t \in FairTasks : PickFair(t)
    \/ PickIdle
    \/ TickFair
    \/ TickRRNotExpire
    \/ TickRRExpire
    \/ YieldCurrent
    \/ BlockCurrent
    \/ \E t \in AllTasks : Wake(t)
    \/ LeaveIdle

Spec == Init /\ [][Next]_vars

=============================================================================
