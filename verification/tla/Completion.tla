--------------------------- MODULE Completion ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS Tasks, MaxCompletes

ASSUME MaxCompletes > 0

States == {"idle", "waiting", "ready", "success", "timeout"}

VARIABLES done, effectiveCompletes, successCount, allDone, pc

vars == <<done, effectiveCompletes, successCount, allDone, pc>>

TypeOK ==
    /\ done \in 0..MaxCompletes
    /\ effectiveCompletes \in 0..MaxCompletes
    /\ successCount \in 0..Cardinality(Tasks)
    /\ allDone \in BOOLEAN
    /\ pc \in [Tasks -> States]

DoneInvariant ==
    allDone \/ done + successCount = effectiveCompletes

AllDoneNoWaiting ==
    allDone => (\A t \in Tasks : pc[t] # "waiting")

AllDoneStable ==
    [](allDone => [](allDone))

Init ==
    /\ done = 0
    /\ effectiveCompletes = 0
    /\ successCount = 0
    /\ allDone = FALSE
    /\ pc = [t \in Tasks |-> "idle"]

(* wait path: allDone already set, so no completion count is consumed. *)
CheckAllDone(t) ==
    /\ pc[t] \in {"idle", "ready"}
    /\ allDone
    /\ pc' = [pc EXCEPT ![t] = "success"]
    /\ UNCHANGED <<done, effectiveCompletes, successCount, allDone>>

(* wait path: consume one pending complete(). *)
CheckDone(t) ==
    /\ pc[t] \in {"idle", "ready"}
    /\ ~allDone
    /\ done > 0
    /\ done' = done - 1
    /\ successCount' = successCount + 1
    /\ pc' = [pc EXCEPT ![t] = "success"]
    /\ UNCHANGED <<effectiveCompletes, allDone>>

(* wait path: no completion available, enter/return to waiter state. *)
CheckBlock(t) ==
    /\ pc[t] \in {"idle", "ready"}
    /\ ~allDone
    /\ done = 0
    /\ pc' = [pc EXCEPT ![t] = "waiting"]
    /\ UNCHANGED <<done, effectiveCompletes, successCount, allDone>>

(* complete(): accumulate one count and wake one waiting task. *)
CompleteWake(t) ==
    /\ ~allDone
    /\ effectiveCompletes < MaxCompletes
    /\ pc[t] = "waiting"
    /\ done' = done + 1
    /\ effectiveCompletes' = effectiveCompletes + 1
    /\ successCount' = successCount
    /\ allDone' = allDone
    /\ pc' = [pc EXCEPT ![t] = "ready"]

CompleteNoWait ==
    /\ ~allDone
    /\ effectiveCompletes < MaxCompletes
    /\ \A t \in Tasks : pc[t] # "waiting"
    /\ done' = done + 1
    /\ effectiveCompletes' = effectiveCompletes + 1
    /\ successCount' = successCount
    /\ allDone' = allDone
    /\ pc' = pc

(* complete_all(): persistent allDone state; wake every current waiter. *)
CompleteAll ==
    /\ ~allDone
    /\ allDone' = TRUE
    /\ done' = done
    /\ effectiveCompletes' = effectiveCompletes
    /\ successCount' = successCount
    /\ pc' = [t \in Tasks |-> IF pc[t] = "waiting" THEN "ready" ELSE pc[t]]

(* Timer expiration: a waiter rechecks allDone/done before returning timeout.
   As with Semaphore.tla this is an over-approximation for untimed waits and
   for tasks that have no timer. *)
TimeoutAllDone(t) ==
    /\ pc[t] \in {"waiting", "ready"}
    /\ allDone
    /\ pc' = [pc EXCEPT ![t] = "success"]
    /\ UNCHANGED <<done, effectiveCompletes, successCount, allDone>>

TimeoutDone(t) ==
    /\ pc[t] \in {"waiting", "ready"}
    /\ ~allDone
    /\ done > 0
    /\ done' = done - 1
    /\ successCount' = successCount + 1
    /\ pc' = [pc EXCEPT ![t] = "success"]
    /\ UNCHANGED <<effectiveCompletes, allDone>>

TimeoutExpire(t) ==
    /\ pc[t] \in {"waiting", "ready"}
    /\ ~allDone
    /\ done = 0
    /\ pc' = [pc EXCEPT ![t] = "timeout"]
    /\ UNCHANGED <<done, effectiveCompletes, successCount, allDone>>

Next ==
    \/ \E t \in Tasks : CheckAllDone(t)
    \/ \E t \in Tasks : CheckDone(t)
    \/ \E t \in Tasks : CheckBlock(t)
    \/ \E t \in Tasks : CompleteWake(t)
    \/ CompleteNoWait
    \/ CompleteAll
    \/ \E t \in Tasks : TimeoutAllDone(t)
    \/ \E t \in Tasks : TimeoutDone(t)
    \/ \E t \in Tasks : TimeoutExpire(t)

Spec == Init /\ [][Next]_vars

=============================================================================
