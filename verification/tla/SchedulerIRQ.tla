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

VARIABLES state, current, runq, need_resched,
          rq_locked, irq_disabled, rq_saved_irq

vars == <<state, current, runq, need_resched,
          rq_locked, irq_disabled, rq_saved_irq>>

TypeOK ==
    /\ state \in [AllIds -> TaskStates]
    /\ state[Null] = "null"
    /\ current \in [CPUs -> {Null} \cup Tasks]
    /\ runq \in [CPUs -> SUBSET Tasks]
    /\ need_resched \in [CPUs -> BOOLEAN]
    /\ rq_locked \in [CPUs -> BOOLEAN]
    /\ irq_disabled \in [CPUs -> BOOLEAN]
    /\ rq_saved_irq \in [CPUs -> BOOLEAN]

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

(* The local rq_lock is always taken with local interrupts disabled. An IRQ
   can therefore not run on the same CPU while this CPU owns its rq_lock. *)
LockIrqInvariant ==
    \A c \in CPUs : rq_locked[c] => irq_disabled[c]

Init ==
    /\ state = [t \in AllIds |-> IF t = Null THEN "null" ELSE "new"]
    /\ current = [c \in CPUs |-> Null]
    /\ runq = [c \in CPUs |-> {}]
    /\ need_resched = [c \in CPUs |-> FALSE]
    /\ rq_locked = [c \in CPUs |-> FALSE]
    /\ irq_disabled = [c \in CPUs |-> FALSE]
    /\ rq_saved_irq = [c \in CPUs |-> FALSE]

(* Only the local CPU locks its own rq_lock in this first lock model. Remote
   CPU access to another CPU's rq_lock is still outside the model. *)
AcquireRqLock(c) ==
    /\ ~rq_locked[c]
    /\ rq_saved_irq' = [rq_saved_irq EXCEPT ![c] = irq_disabled[c]]
    /\ rq_locked' = [rq_locked EXCEPT ![c] = TRUE]
    /\ irq_disabled' = [irq_disabled EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<state, current, runq, need_resched>>

ReleaseRqLock(c) ==
    /\ rq_locked[c]
    /\ rq_locked' = [rq_locked EXCEPT ![c] = FALSE]
    /\ irq_disabled' = [irq_disabled EXCEPT ![c] = rq_saved_irq[c]]
    /\ UNCHANGED <<state, current, runq, need_resched, rq_saved_irq>>

Create(t) ==
    /\ state[t] = "new"
    /\ rq_locked[Affinity(t)]
    /\ irq_disabled[Affinity(t)]
    /\ state' = [state EXCEPT ![t] = "ready"]
    /\ runq' = [runq EXCEPT ![Affinity(t)] = runq[Affinity(t)] \cup {t}]
    /\ UNCHANGED <<current, need_resched, rq_locked, irq_disabled, rq_saved_irq>>

Dispatch(c, t) ==
    /\ current[c] = Null
    /\ t \in runq[c]
    /\ rq_locked[c]
    /\ irq_disabled[c]
    /\ current' = [current EXCEPT ![c] = t]
    /\ runq' = [runq EXCEPT ![c] = runq[c] \ {t}]
    /\ state' = [state EXCEPT ![t] = "running"]
    /\ need_resched' = [need_resched EXCEPT ![c] = FALSE]
    /\ UNCHANGED <<rq_locked, irq_disabled, rq_saved_irq>>

(* A timer IRQ / resched IPI only marks need_resched. It is allowed only when
   the local CPU is not in an IRQ-disabled region. It does not itself mutate
   the task/runqueue state. *)
TimerIRQ(c) ==
    /\ ~irq_disabled[c]
    /\ need_resched' = [need_resched EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<state, current, runq, rq_locked, irq_disabled, rq_saved_irq>>

ReschedIPI(c) ==
    /\ ~irq_disabled[c]
    /\ need_resched' = [need_resched EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<state, current, runq, rq_locked, irq_disabled, rq_saved_irq>>

(* Trap return or explicit preemption point: consume need_resched under the
   rq_lock and put current back on its runqueue. *)
Preempt(c) ==
    /\ current[c] /= Null
    /\ need_resched[c]
    /\ rq_locked[c]
    /\ irq_disabled[c]
    /\ state[current[c]] = "running"
    /\ state' = [state EXCEPT ![current[c]] = "ready"]
    /\ runq' = [runq EXCEPT ![c] = runq[c] \cup {current[c]}]
    /\ current' = [current EXCEPT ![c] = Null]
    /\ need_resched' = [need_resched EXCEPT ![c] = FALSE]
    /\ UNCHANGED <<rq_locked, irq_disabled, rq_saved_irq>>

(* Voluntary yield has the same state effect as preemption, but does not
   require need_resched. *)
YieldCurrent(c) ==
    /\ current[c] /= Null
    /\ rq_locked[c]
    /\ irq_disabled[c]
    /\ state[current[c]] = "running"
    /\ state' = [state EXCEPT ![current[c]] = "ready"]
    /\ runq' = [runq EXCEPT ![c] = runq[c] \cup {current[c]}]
    /\ current' = [current EXCEPT ![c] = Null]
    /\ UNCHANGED <<need_resched, rq_locked, irq_disabled, rq_saved_irq>>

BlockCurrent(c) ==
    /\ current[c] /= Null
    /\ rq_locked[c]
    /\ irq_disabled[c]
    /\ state[current[c]] = "running"
    /\ state' = [state EXCEPT ![current[c]] = "blocked"]
    /\ current' = [current EXCEPT ![c] = Null]
    /\ UNCHANGED <<runq, need_resched, rq_locked, irq_disabled, rq_saved_irq>>

Wake(t) ==
    /\ state[t] = "blocked"
    /\ rq_locked[Affinity(t)]
    /\ irq_disabled[Affinity(t)]
    /\ state' = [state EXCEPT ![t] = "ready"]
    /\ runq' = [runq EXCEPT ![Affinity(t)] = runq[Affinity(t)] \cup {t}]
    /\ UNCHANGED <<current, need_resched, rq_locked, irq_disabled, rq_saved_irq>>

ExitCurrent(c) ==
    /\ current[c] /= Null
    /\ rq_locked[c]
    /\ irq_disabled[c]
    /\ state[current[c]] = "running"
    /\ state' = [state EXCEPT ![current[c]] = "dead"]
    /\ current' = [current EXCEPT ![c] = Null]
    /\ UNCHANGED <<runq, need_resched, rq_locked, irq_disabled, rq_saved_irq>>

Next ==
    \/ \E c \in CPUs : AcquireRqLock(c)
    \/ \E c \in CPUs : ReleaseRqLock(c)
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
