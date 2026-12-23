--------------------------- MODULE SchedulerLocks ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS CPUs

Null == 0

VARIABLES owner, held, request, waiting, irq

vars == <<owner, held, request, waiting, irq>>

TypeOK ==
    /\ owner \in [CPUs -> {Null} \cup CPUs]
    /\ held \in [CPUs -> SUBSET CPUs]
    /\ request \in [CPUs -> SUBSET CPUs]
    /\ waiting \in [CPUs -> {Null} \cup CPUs]
    /\ irq \in [CPUs -> {"none", "waiting", "holding"}]

OwnerConsistent ==
    \A d \in CPUs : \A t \in CPUs : (t \in held[d]) <=> (owner[t] = d)

HeldRequestDisjoint ==
    \A d \in CPUs : held[d] \cap request[d] = {}

WaitingInRequest ==
    \A d \in CPUs : waiting[d] /= Null => waiting[d] \in request[d]

(* A CPU acquires the lowest remaining target first. It must never wait for a
   target below a lock it already holds. *)
LockOrder ==
    \A d \in CPUs :
        IF waiting[d] /= Null
        THEN \A h \in held[d] : h < waiting[d]
        ELSE TRUE

NoSelfWait ==
    \A d \in CPUs :
        IF waiting[d] /= Null
        THEN owner[waiting[d]] /= d
        ELSE TRUE

(* With two CPUs, this directly excludes the only possible two-CPU wait cycle. *)
NoTwoCpuWaitCycle ==
    \A d1 \in CPUs : \A d2 \in CPUs :
        (d1 /= d2) =>
            IF waiting[d1] /= Null /\ waiting[d2] /= Null
            THEN ~(owner[waiting[d1]] = d2 /\ owner[waiting[d2]] = d1)
            ELSE TRUE

IrqWaitNoLocks ==
    \A c \in CPUs : irq[c] = "waiting" => held[c] = {}

IrqHoldingOwnsLock ==
    \A c \in CPUs :
        irq[c] = "holding" => (held[c] = {c} /\ owner[c] = c)

Init ==
    /\ owner = [c \in CPUs |-> Null]
    /\ held = [c \in CPUs |-> {}]
    /\ request = [c \in CPUs |-> {}]
    /\ waiting = [c \in CPUs |-> Null]
    /\ irq = [c \in CPUs |-> "none"]

(* A scheduler operation can request one lock or a CPU pair. The model always
   takes the minimum remaining target first, matching the ascending pair-lock
   rule. Local IRQ is then disabled until the operation releases its locks. *)
StartRequest(d, targets) ==
    /\ irq[d] = "none"
    /\ held[d] = {}
    /\ request[d] = {}
    /\ waiting[d] = Null
    /\ targets /= {}
    /\ targets \subseteq CPUs
    /\ request' = [request EXCEPT ![d] = targets]
    /\ UNCHANGED <<owner, held, waiting, irq>>

AcquireNext(d, t) ==
    /\ irq[d] = "none"
    /\ waiting[d] = Null
    /\ t \in request[d]
    /\ \A u \in request[d] : t <= u
    /\ owner[t] = Null
    /\ owner' = [owner EXCEPT ![t] = d]
    /\ held' = [held EXCEPT ![d] = held[d] \cup {t}]
    /\ request' = [request EXCEPT ![d] = request[d] \ {t}]
    /\ UNCHANGED <<waiting, irq>>

WaitNext(d, t) ==
    /\ irq[d] = "none"
    /\ waiting[d] = Null
    /\ t \in request[d]
    /\ \A u \in request[d] : t <= u
    /\ owner[t] /= Null
    /\ waiting' = [waiting EXCEPT ![d] = t]
    /\ UNCHANGED <<owner, held, request, irq>>

AcquireWait(d, t) ==
    /\ irq[d] = "none"
    /\ waiting[d] = t
    /\ owner[t] = Null
    /\ owner' = [owner EXCEPT ![t] = d]
    /\ held' = [held EXCEPT ![d] = held[d] \cup {t}]
    /\ request' = [request EXCEPT ![d] = request[d] \ {t}]
    /\ waiting' = [waiting EXCEPT ![d] = Null]
    /\ UNCHANGED irq

Release(d) ==
    /\ irq[d] = "none"
    /\ waiting[d] = Null
    /\ request[d] = {}
    /\ held[d] /= {}
    /\ owner' = [x \in CPUs |-> IF x \in held[d] THEN Null ELSE owner[x]]
    /\ held' = [held EXCEPT ![d] = {}]
    /\ UNCHANGED <<request, waiting, irq>>

(* A local interrupt may arrive when this CPU holds no lock, is not starting an
   operation, and is not in the middle of a lock acquisition. If another CPU
   holds this CPU's rq_lock, the handler enters the waiting state. *)
TriggerIRQ(c) ==
    /\ irq[c] = "none"
    /\ held[c] = {}
    /\ request[c] = {}
    /\ waiting[c] = Null
    /\ irq' = [irq EXCEPT ![c] = "waiting"]
    /\ UNCHANGED <<owner, held, request, waiting>>

IrqAcquire(c) ==
    /\ irq[c] = "waiting"
    /\ owner[c] = Null
    /\ owner' = [owner EXCEPT ![c] = c]
    /\ held' = [held EXCEPT ![c] = {c}]
    /\ irq' = [irq EXCEPT ![c] = "holding"]
    /\ UNCHANGED <<request, waiting>>

IrqRelease(c) ==
    /\ irq[c] = "holding"
    /\ owner[c] = c
    /\ owner' = [owner EXCEPT ![c] = Null]
    /\ held' = [held EXCEPT ![c] = {}]
    /\ irq' = [irq EXCEPT ![c] = "none"]
    /\ UNCHANGED <<request, waiting>>

Next ==
    \/ \E d \in CPUs : \E targets \in SUBSET CPUs : StartRequest(d, targets)
    \/ \E d \in CPUs : \E t \in request[d] : AcquireNext(d, t)
    \/ \E d \in CPUs : \E t \in request[d] : WaitNext(d, t)
    \/ \E d \in CPUs : \E t \in request[d] : AcquireWait(d, t)
    \/ \E d \in CPUs : Release(d)
    \/ \E c \in CPUs : TriggerIRQ(c)
    \/ \E c \in CPUs : IrqAcquire(c)
    \/ \E c \in CPUs : IrqRelease(c)

Spec == Init /\ [][Next]_vars

=============================================================================
