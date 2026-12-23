--------------------------- MODULE RTMutex ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS Tasks, Mutexes

Null == 0

VARIABLES owner, waiters, blockedOn

vars == <<owner, waiters, blockedOn>>

BasePrio(t) == IF t = 1 THEN 30 ELSE IF t = 2 THEN 20 ELSE 10

WaitsFor(u, v) ==
    \E m \in Mutexes : blockedOn[u] = m /\ owner[m] = v

RECURSIVE Reaches(_, _, _)
Reaches(u, v, k) ==
    u = v \/ (k > 0 /\ \E w \in Tasks : WaitsFor(u, w) /\ Reaches(w, v, k - 1))

MaxOf(S) == CHOOSE x \in S : \A y \in S : x >= y

Effective(t) ==
    MaxOf({BasePrio(u) : u \in {v \in Tasks : Reaches(v, t, 3)}})

HasCycle ==
    \E u \in Tasks : \E v \in Tasks : WaitsFor(u, v) /\ Reaches(v, u, 3)

TypeOK ==
    /\ owner \in [Mutexes -> {Null} \cup Tasks]
    /\ waiters \in [Mutexes -> SUBSET Tasks]
    /\ blockedOn \in [Tasks -> {Null} \cup Mutexes]

WaitersBlocked ==
    \A m \in Mutexes : \A t \in waiters[m] : blockedOn[t] = m

BlockedInWaiters ==
    \A t \in Tasks :
        blockedOn[t] /= Null => t \in waiters[blockedOn[t]]

NoFreeWithWaiters ==
    \A m \in Mutexes : owner[m] = Null => waiters[m] = {}

NoRecursive ==
    \A t \in Tasks : \A m \in Mutexes : blockedOn[t] = m => owner[m] /= t

NoWaitCycle ==
    ~HasCycle

OwnerInheritsMax ==
    \A m \in Mutexes : \A w \in waiters[m] : Effective(owner[m]) >= Effective(w)

Init ==
    /\ owner = [m \in Mutexes |-> Null]
    /\ waiters = [m \in Mutexes |-> {}]
    /\ blockedOn = [t \in Tasks |-> Null]

LockFree(t, m) ==
    /\ blockedOn[t] = Null
    /\ owner[m] = Null
    /\ waiters[m] = {}
    /\ owner' = [owner EXCEPT ![m] = t]
    /\ UNCHANGED <<waiters, blockedOn>>

LockBlock(t, m) ==
    /\ blockedOn[t] = Null
    /\ owner[m] /= Null
    /\ owner[m] /= t
    /\ ~Reaches(owner[m], t, 3)
    /\ blockedOn' = [blockedOn EXCEPT ![t] = m]
    /\ waiters' = [waiters EXCEPT ![m] = waiters[m] \cup {t}]
    /\ UNCHANGED owner

UnlockEmpty(t, m) ==
    /\ owner[m] = t
    /\ waiters[m] = {}
    /\ owner' = [owner EXCEPT ![m] = Null]
    /\ UNCHANGED <<waiters, blockedOn>>

UnlockHandoff(t, m, w) ==
    /\ owner[m] = t
    /\ w \in waiters[m]
    /\ \A u \in waiters[m] : Effective(w) >= Effective(u)
    /\ owner' = [owner EXCEPT ![m] = w]
    /\ blockedOn' = [blockedOn EXCEPT ![w] = Null]
    /\ waiters' = [waiters EXCEPT ![m] = waiters[m] \ {w}]

Next ==
    \/ \E t \in Tasks : \E m \in Mutexes : LockFree(t, m)
    \/ \E t \in Tasks : \E m \in Mutexes : LockBlock(t, m)
    \/ \E t \in Tasks : \E m \in Mutexes : UnlockEmpty(t, m)
    \/ \E t \in Tasks : \E m \in Mutexes : \E w \in Tasks : UnlockHandoff(t, m, w)

Spec == Init /\ [][Next]_vars

=============================================================================
