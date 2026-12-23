--------------------------- MODULE SchedulerIRQ ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS CPUs, Tasks

Null == 0
TaskStates == {"null", "new", "ready", "running", "blocked", "dead"}
AllIds == {Null} \cup Tasks

(* First model: fixed affinity, for example task 1 stays on CPU 1 and the
   remaining tasks stay on CPU 2. Migration is intentionally outside this
   first version. *)
Affinity(t) == IF t = 1 THEN 1 ELSE 2

VARIABLES state, current, runq, need_resched

vars == <<state, current, runq, need_resched>>

TypeOK ==
    /\ state \in [AllIds -> TaskStates]
    /\ state[Null] = "null"
    /\ current \in [CPUs -> {Null} \cup Tasks]
    /\ runq \in [CPUs -> SUBSET Tasks]
    /\ need_resched \in [CPUs -> BOOLEAN]

CurrentRunning ==
    \A c \in CPUs : current[c] /= Null => state[current[c]] = "running"

RunningIsCurrent ==
    \A t \in Tasks : state[t] = "running" => \E c \in CPUs : current[c] = t

ReadyInRunq ==
    \A t \in Tasks : state[t] = "ready" => \E c \in CPUs : t \in runq[c]

RunqReady ==
    \A c \in CPUs : \A t \in runq[c] : state[t] = "ready"

CurrentNotInRunq ==
    \A c \in CPUs : current[c] /= Null => \A d \in CPUs : current[c] \notin runq[d]

NoTaskInTwoRunqs ==
    \A c1 \in CPUs : \A c2 \in CPUs : c1 # c2 => runq[c1] \cap runq[c2] = {}

CurrentAffinity ==
    \A c \in CPUs : current[c] /= Null => Affinity(current[c]) = c

RunqAffinity ==
    \A c \in CPUs : \A t \in runq[c] : Affinity(t) = c

UniqueCurrent ==
    \A c1 \in CPUs : \A c2 \in CPUs :
        (c1 # c2 /\ current[c1] /= Null /\ current[c2] /= Null) =>
            current[c1] # current[c2]

Init ==
    /\ state = [t \in AllIds |-> IF t = Null THEN "null" ELSE "new"]
    /\ current = [c \in CPUs |-> Null]
    /\ runq = [c \in CPUs |-> {}]
    /\ need_resched = [c \in CPUs |-> FALSE]

Create(t) ==
    /\ state[t] = "new"
    /\ state' = [state EXCEPT ![t] = "ready"]
    /\ runq' = [runq EXCEPT ![Affinity(t)] = runq[Affinity(t)] \cup {t}]
    /\ UNCHANGED <<current, need_resched>>

Dispatch(c, t) ==
    /\ current[c] = Null
    /\ t \in runq[c]
    /\ current' = [current EXCEPT ![c] = t]
    /\ runq' = [runq EXCEPT ![c] = runq[c] \ {t}]
    /\ state' = [state EXCEPT ![t] = "running"]
    /\ need_resched' = [need_resched EXCEPT ![c] = FALSE]

(* A timer IRQ / resched IPI only marks need_resched. It does not itself
   mutate the task/runqueue state. The trap-return/preemption action below is
   the place where a running task is moved back to READY. *)
TimerIRQ(c) ==
    /\ need_resched' = [need_resched EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<state, current, runq>>

ReschedIPI(c) ==
    /\ need_resched' = [need_resched EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<state, current, runq>>

(* Trap return or explicit preemption point: consume need_resched and put the
   current task back on its runqueue. *)
Preempt(c) ==
    /\ current[c] /= Null
    /\ need_resched[c]
    /\ state[current[c]] = "running"
    /\ state' = [state EXCEPT ![current[c]] = "ready"]
    /\ runq' = [runq EXCEPT ![c] = runq[c] \cup {current[c]}]
    /\ current' = [current EXCEPT ![c] = Null]
    /\ need_resched' = [need_resched EXCEPT ![c] = FALSE]

(* Voluntary yield has the same state effect as preemption, but does not
   require need_resched. *)
YieldCurrent(c) ==
    /\ current[c] /= Null
    /\ state[current[c]] = "running"
    /\ state' = [state EXCEPT ![current[c]] = "ready"]
    /\ runq' = [runq EXCEPT ![c] = runq[c] \cup {current[c]}]
    /\ current' = [current EXCEPT ![c] = Null]
    /\ UNCHANGED need_resched

BlockCurrent(c) ==
    /\ current[c] /= Null
    /\ state[current[c]] = "running"
    /\ state' = [state EXCEPT ![current[c]] = "blocked"]
    /\ current' = [current EXCEPT ![c] = Null]
    /\ UNCHANGED <<runq, need_resched>>

Wake(t) ==
    /\ state[t] = "blocked"
    /\ state' = [state EXCEPT ![t] = "ready"]
    /\ runq' = [runq EXCEPT ![Affinity(t)] = runq[Affinity(t)] \cup {t}]
    /\ UNCHANGED <<current, need_resched>>

ExitCurrent(c) ==
    /\ current[c] /= Null
    /\ state[current[c]] = "running"
    /\ state' = [state EXCEPT ![current[c]] = "dead"]
    /\ current' = [current EXCEPT ![c] = Null]
    /\ UNCHANGED <<runq, need_resched>>

Next ==
    \/ \E t \in Tasks : Create(t)
    \/ \E c \in CPUs : \E t \in Tasks : Dispatch(c, t)
    \/ \E c \in CPUs : TimerIRQ(c)
    \/ \E c \in CPUs : ReschedIPI(c)
    \/ \E c \in CPUs : Preempt(c)
    \/ \E c \in CPUs : YieldCurrent(c)
    \/ \E c \in CPUs : BlockCurrent(c)
    \/ \E t \in Tasks : Wake(t)
    \/ \E c \in CPUs : ExitCurrent(c)

Spec == Init /\ [][Next]_vars

=============================================================================
