--------------------------- MODULE WaitQueue ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS Tasks

VARIABLES cond, state, waiters, allSignaled

vars == <<cond, state, waiters, allSignaled>>

TypeOK ==
    /\ cond \in BOOLEAN
    /\ state \in [Tasks -> {"ready", "blocked"}]
    /\ waiters \subseteq Tasks
    /\ allSignaled \in BOOLEAN

BlockedInWaiters ==
    \A t \in Tasks : state[t] = "blocked" => t \in waiters

WaitersKnown ==
    \A t \in Tasks :
        t \in waiters => state[t] \in {"blocked", "ready"}

SignalAllClean ==
    allSignaled => (waiters = {} /\ (\A t \in Tasks : state[t] /= "blocked"))

Init ==
    /\ cond = FALSE
    /\ state = [t \in Tasks |-> "ready"]
    /\ waiters = {}
    /\ allSignaled = FALSE

(* The wait loop checks cond under the queue lock before blocking. *)
WaitBlock(t) ==
    /\ state[t] = "ready"
    /\ ~cond
    /\ state' = [state EXCEPT ![t] = "blocked"]
    /\ waiters' = waiters \cup {t}
    /\ allSignaled' = FALSE
    /\ UNCHANGED cond

TimeoutWake(t) ==
    /\ state[t] = "blocked"
    /\ t \in waiters
    /\ state' = [state EXCEPT ![t] = "ready"]
    /\ UNCHANGED <<cond, waiters, allSignaled>>

(* The timed task later runs and removes its stale waiter node. *)
CleanupStale(t) ==
    /\ t \in waiters
    /\ state[t] = "ready"
    /\ waiters' = waiters \ {t}
    /\ UNCHANGED <<cond, state, allSignaled>>

(* signal_one: set the condition and wake one actually-blocked waiter. Stale
   (timed-out but still linked) nodes are skipped; if every queued node is
   stale, the queue is drained. *)
SignalOneWake(t) ==
    /\ t \in waiters
    /\ state[t] = "blocked"
    /\ cond' = TRUE
    /\ state' = [state EXCEPT ![t] = "ready"]
    /\ waiters' = waiters \ {t}
    /\ allSignaled' = FALSE

SignalOneDrainStale ==
    /\ ~(\E t \in waiters : state[t] = "blocked")
    /\ cond' = TRUE
    /\ waiters' = {}
    /\ allSignaled' = FALSE
    /\ UNCHANGED state

SignalAll ==
    /\ cond' = TRUE
    /\ allSignaled' = TRUE
    /\ waiters' = {}
    /\ state' = [t \in Tasks |-> "ready"]

UpdateOnly ==
    /\ cond' = TRUE
    /\ allSignaled' = FALSE
    /\ UNCHANGED <<state, waiters>>

Next ==
    \/ \E t \in Tasks : WaitBlock(t)
    \/ \E t \in Tasks : TimeoutWake(t)
    \/ \E t \in Tasks : CleanupStale(t)
    \/ \E t \in Tasks : SignalOneWake(t)
    \/ SignalOneDrainStale
    \/ SignalAll
    \/ UpdateOnly

Spec == Init /\ [][Next]_vars

=============================================================================
