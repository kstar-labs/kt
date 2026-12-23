--------------------------- MODULE Mutex ---------------------------
EXTENDS Naturals, Sequences

CONSTANTS Tasks

Null == 0

VARIABLES owner, state, waiters

vars == <<owner, state, waiters>>

InWaiters(t) ==
    \E i \in 1..Len(waiters) : waiters[i] = t

TypeOK ==
    /\ owner \in {Null} \cup Tasks
    /\ state \in [Tasks -> {"ready", "blocked"}]
    /\ waiters \in Seq(Tasks)

OwnerReady ==
    owner /= Null =>
        (state[owner] = "ready" /\ ~InWaiters(owner))

WaitersBlocked ==
    \A i \in 1..Len(waiters) : state[waiters[i]] = "blocked"

BlockedInWaiters ==
    \A t \in Tasks : state[t] = "blocked" => InWaiters(t)

WaitersUnique ==
    \A i \in 1..Len(waiters) :
        \A j \in 1..Len(waiters) :
            i # j => waiters[i] # waiters[j]

Init ==
    /\ owner = Null
    /\ state = [t \in Tasks |-> "ready"]
    /\ waiters = <<>>

Acquire(t) ==
    /\ owner = Null
    /\ state[t] = "ready"
    /\ ~InWaiters(t)
    /\ owner' = t
    /\ UNCHANGED <<state, waiters>>

Block(t) ==
    /\ owner /= Null
    /\ owner /= t
    /\ state[t] = "ready"
    /\ ~InWaiters(t)
    /\ state' = [state EXCEPT ![t] = "blocked"]
    /\ waiters' = Append(waiters, t)
    /\ UNCHANGED owner

UnlockDirect(t) ==
    /\ owner = t
    /\ Len(waiters) = 0
    /\ owner' = Null
    /\ UNCHANGED <<state, waiters>>

UnlockWake(t, w) ==
    /\ owner = t
    /\ Len(waiters) > 0
    /\ w = Head(waiters)
    /\ owner' = Null
    /\ state' = [state EXCEPT ![w] = "ready"]
    /\ waiters' = Tail(waiters)

Next ==
    \/ \E t \in Tasks : Acquire(t)
    \/ \E t \in Tasks : Block(t)
    \/ \E t \in Tasks : UnlockDirect(t)
    \/ \E t \in Tasks : \E w \in Tasks : UnlockWake(t, w)

Spec == Init /\ [][Next]_vars

=============================================================================
