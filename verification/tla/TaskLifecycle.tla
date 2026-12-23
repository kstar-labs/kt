--------------------------- MODULE TaskLifecycle ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS Slots, MaxGen

Null == 0
States == {"new", "ready", "running", "blocked", "dead"}

VARIABLES state, generation, exitDone, claimed, current, runq

vars == <<state, generation, exitDone, claimed, current, runq>>

TypeOK ==
    /\ state \in [Slots -> States]
    /\ generation \in [Slots -> 0..MaxGen]
    /\ exitDone \in [Slots -> BOOLEAN]
    /\ claimed \in [Slots -> BOOLEAN]
    /\ current \in {Null} \cup Slots
    /\ runq \in SUBSET Slots

CurrentRunning ==
    \A s \in Slots : current = s => state[s] = "running"

RunningIsCurrent ==
    \A s \in Slots : state[s] = "running" => current = s

RunqReady ==
    \A s \in Slots : s \in runq => state[s] = "ready"

CurrentNotInRunq ==
    current /= Null => current \notin runq

ClaimedNotNew ==
    \A s \in Slots : claimed[s] => state[s] /= "new"

ExitDoneDead ==
    \A s \in Slots : exitDone[s] => state[s] = "dead"

NewSlotClean ==
    \A s \in Slots : state[s] = "new" =>
        (~claimed[s] /\ ~exitDone[s] /\ s \notin runq /\ current /= s)

GenerationPositive ==
    \A s \in Slots : state[s] /= "new" => generation[s] > 0

Init ==
    /\ state = [s \in Slots |-> "new"]
    /\ generation = [s \in Slots |-> 0]
    /\ exitDone = [s \in Slots |-> FALSE]
    /\ claimed = [s \in Slots |-> FALSE]
    /\ current = Null
    /\ runq = {}

(* Create a task in a free slot. The slot must have been released by join, or
   never used; generation is bumped so old handles become stale. *)
Create(s) ==
    /\ state[s] = "new"
    /\ ~claimed[s]
    /\ generation[s] < MaxGen
    /\ state' = [state EXCEPT ![s] = "ready"]
    /\ generation' = [generation EXCEPT ![s] = generation[s] + 1]
    /\ exitDone' = [exitDone EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<claimed, current, runq>>

Enqueue(s) ==
    /\ state[s] = "ready"
    /\ s \notin runq
    /\ current /= s
    /\ runq' = runq \cup {s}
    /\ UNCHANGED <<state, generation, exitDone, claimed, current>>

Dispatch(s) ==
    /\ current = Null
    /\ s \in runq
    /\ current' = s
    /\ state' = [state EXCEPT ![s] = "running"]
    /\ runq' = runq \ {s}
    /\ UNCHANGED <<generation, exitDone, claimed>>

(* Scheduler yield/preemption point: current goes back to READY/runq. *)
YieldCurrent ==
    /\ current /= Null
    /\ current' = Null
    /\ state' = [state EXCEPT ![current] = "ready"]
    /\ runq' = runq \cup {current}
    /\ UNCHANGED <<generation, exitDone, claimed>>

BlockCurrent ==
    /\ current /= Null
    /\ current' = Null
    /\ state' = [state EXCEPT ![current] = "blocked"]
    /\ UNCHANGED <<generation, exitDone, claimed, runq>>

Wake(s) ==
    /\ state[s] = "blocked"
    /\ state' = [state EXCEPT ![s] = "ready"]
    /\ runq' = runq \cup {s}
    /\ UNCHANGED <<generation, exitDone, claimed, current>>

(* exit(): publish DEAD and hand the CPU away. The joiner must still wait for
   FinishExit(), which represents the next switch signing off the dead task. *)
ExitCurrent ==
    /\ current /= Null
    /\ current' = Null
    /\ state' = [state EXCEPT ![current] = "dead"]
    /\ exitDone' = [exitDone EXCEPT ![current] = FALSE]
    /\ UNCHANGED <<generation, claimed, runq>>

(* The next task's switch path publishes exit.done after the dead task has
   left its stack. It must not be the dead task itself. *)
FinishExit(s) ==
    /\ state[s] = "dead"
    /\ ~exitDone[s]
    /\ current /= Null
    /\ current /= s
    /\ exitDone' = [exitDone EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<state, generation, claimed, current, runq>>

(* A joiner may claim a live or dead task, but only a dead task whose switch
   has been signed off can be released. A slot cannot be reclaimed twice. *)
JoinClaim(s) ==
    /\ state[s] /= "new"
    /\ ~claimed[s]
    /\ claimed' = [claimed EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<state, generation, exitDone, current, runq>>

JoinRelease(s) ==
    /\ claimed[s]
    /\ state[s] = "dead"
    /\ exitDone[s]
    /\ state' = [state EXCEPT ![s] = "new"]
    /\ exitDone' = [exitDone EXCEPT ![s] = FALSE]
    /\ claimed' = [claimed EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<generation, current, runq>>

Next ==
    \/ \E s \in Slots : Create(s)
    \/ \E s \in Slots : Enqueue(s)
    \/ \E s \in Slots : Dispatch(s)
    \/ YieldCurrent
    \/ BlockCurrent
    \/ \E s \in Slots : Wake(s)
    \/ ExitCurrent
    \/ \E s \in Slots : FinishExit(s)
    \/ \E s \in Slots : JoinClaim(s)
    \/ \E s \in Slots : JoinRelease(s)

Spec == Init /\ [][Next]_vars

=============================================================================
