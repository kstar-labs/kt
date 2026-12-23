--------------------------- MODULE Semaphore ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS Tasks, MaxCount, MaxUps

ASSUME MaxCount > 0 /\ MaxUps > 0

States == {"idle", "waiting", "ready", "critical", "done", "timeout"}

VARIABLES count, ups, acquired, pc

vars == <<count, ups, acquired, pc>>

TypeOK ==
    /\ count \in 0..MaxCount
    /\ ups \in 0..MaxUps
    /\ acquired \in 0..Cardinality(Tasks)
    /\ pc \in [Tasks -> States]

CountInvariant ==
    count + acquired = ups

AcquiredInvariant ==
    acquired = Cardinality({t \in Tasks : pc[t] = "critical" \/ pc[t] = "done"})

Init ==
    /\ count = 0
    /\ ups = 0
    /\ acquired = 0
    /\ pc = [t \in Tasks |-> "idle"]

(* A task checks the count while entering down or while rechecking after a wake. *)
DownAvailable(t) ==
    /\ pc[t] \in {"idle", "ready"}
    /\ count > 0
    /\ count' = count - 1
    /\ ups' = ups
    /\ acquired' = acquired + 1
    /\ pc' = [pc EXCEPT ![t] = "critical"]

(* No permit is available: the task enters/returns to the waiter state. *)
DownBlock(t) ==
    /\ pc[t] \in {"idle", "ready"}
    /\ count = 0
    /\ count' = count
    /\ ups' = ups
    /\ acquired' = acquired
    /\ pc' = [pc EXCEPT ![t] = "waiting"]

(* up() increments the count and wakes one waiting task, if one exists. *)
UpWake(t) ==
    /\ pc[t] = "waiting"
    /\ count < MaxCount
    /\ ups < MaxUps
    /\ count' = count + 1
    /\ ups' = ups + 1
    /\ acquired' = acquired
    /\ pc' = [pc EXCEPT ![t] = "ready"]

UpNoWait ==
    /\ \A t \in Tasks : pc[t] # "waiting"
    /\ count < MaxCount
    /\ ups < MaxUps
    /\ count' = count + 1
    /\ ups' = ups + 1
    /\ acquired' = acquired
    /\ pc' = pc

(* A task that acquired a permit eventually returns it. *)
Leave(t) ==
    /\ pc[t] = "critical"
    /\ count' = count
    /\ ups' = ups
    /\ acquired' = acquired
    /\ pc' = [pc EXCEPT ![t] = "done"]

(* Timer expiration: after waking, the task rechecks the count first, then
   either succeeds or times out.  The model allows this nondeterministic
   timer event for any waiting/ready task; it is an over-approximation of
   timed waits. *)
Timeout(t) ==
    /\ pc[t] \in {"waiting", "ready"}
    /\ IF count > 0
       THEN
         /\ count' = count - 1
         /\ acquired' = acquired + 1
         /\ pc' = [pc EXCEPT ![t] = "critical"]
       ELSE
         /\ pc' = [pc EXCEPT ![t] = "timeout"]
         /\ UNCHANGED <<count, acquired>>
    /\ ups' = ups

Next ==
    \/ \E t \in Tasks : DownAvailable(t)
    \/ \E t \in Tasks : DownBlock(t)
    \/ \E t \in Tasks : UpWake(t)
    \/ UpNoWait
    \/ \E t \in Tasks : Leave(t)
    \/ \E t \in Tasks : Timeout(t)

Spec == Init /\ [][Next]_vars

=============================================================================
