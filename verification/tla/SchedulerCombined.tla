--------------------------- MODULE SchedulerCombined ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS CPUs, Tasks

Null == 0
States == {"new", "ready", "running", "blocked", "dead"}

Affinity(t) == IF t = 1 THEN 1 ELSE 2

VARIABLES state, current, runq, need_resched,
          owner, held, request, waiting, irq

vars == <<state, current, runq, need_resched,
          owner, held, request, waiting, irq>>

TypeOK ==
    /\ state \in [Tasks -> States]
    /\ current \in [CPUs -> {Null} \cup Tasks]
    /\ runq \in [CPUs -> SUBSET Tasks]
    /\ need_resched \in [CPUs -> BOOLEAN]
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

CurrentRunning ==
    \A c \in CPUs :
        IF current[c] = Null
        THEN TRUE
        ELSE state[current[c]] = "running"

RunningIsCurrent ==
    \A t \in Tasks :
        state[t] = "running" => \E c \in CPUs : current[c] = t

ReadyInRunq ==
    \A t \in Tasks :
        state[t] = "ready" => \E c \in CPUs : t \in runq[c]

RunqReady ==
    \A c \in CPUs : \A t \in runq[c] : state[t] = "ready"

CurrentNotInRunq ==
    \A c \in CPUs :
        IF current[c] = Null
        THEN TRUE
        ELSE \A d \in CPUs : current[c] \notin runq[d]

NoTaskInTwoRunqs ==
    \A c1 \in CPUs : \A c2 \in CPUs :
        c1 # c2 => runq[c1] \cap runq[c2] = {}

CurrentAffinity ==
    \A c \in CPUs :
        IF current[c] = Null THEN TRUE ELSE Affinity(current[c]) = c

RunqAffinity ==
    \A c \in CPUs : \A t \in runq[c] : Affinity(t) = c

UniqueCurrent ==
    \A c1 \in CPUs : \A c2 \in CPUs :
        (c1 # c2 /\ current[c1] /= Null /\ current[c2] /= Null) =>
            current[c1] # current[c2]

Init ==
    /\ state = [t \in Tasks |-> "new"]
    /\ current = [c \in CPUs |-> Null]
    /\ runq = [c \in CPUs |-> {}]
    /\ need_resched = [c \in CPUs |-> FALSE]
    /\ owner = [c \in CPUs |-> Null]
    /\ held = [c \in CPUs |-> {}]
    /\ request = [c \in CPUs |-> {}]
    /\ waiting = [c \in CPUs |-> Null]
    /\ irq = [c \in CPUs |-> "none"]

(* CanAct(d,c): CPU d has acquired target CPU c's lock and all locks of this
   operation; its local interrupts are disabled because it holds a lock. *)
CanAct(d, c) ==
    /\ owner[c] = d
    /\ request[d] = {}
    /\ waiting[d] = Null
    /\ irq[d] = "none"

LocalReady(c) ==
    /\ owner[c] = c
    /\ request[c] = {}
    /\ waiting[c] = Null
    /\ irq[c] = "none"

StartRequest(d, targets) ==
    /\ irq[d] = "none"
    /\ held[d] = {}
    /\ request[d] = {}
    /\ waiting[d] = Null
    /\ targets /= {}
    /\ targets \subseteq CPUs
    /\ request' = [request EXCEPT ![d] = targets]
    /\ UNCHANGED <<state, current, runq, need_resched,
                   owner, held, waiting, irq>>

AcquireNext(d, t) ==
    /\ irq[d] = "none"
    /\ waiting[d] = Null
    /\ t \in request[d]
    /\ \A u \in request[d] : t <= u
    /\ owner[t] = Null
    /\ owner' = [owner EXCEPT ![t] = d]
    /\ held' = [held EXCEPT ![d] = held[d] \cup {t}]
    /\ request' = [request EXCEPT ![d] = request[d] \ {t}]
    /\ UNCHANGED <<state, current, runq, need_resched, waiting, irq>>

WaitNext(d, t) ==
    /\ irq[d] = "none"
    /\ waiting[d] = Null
    /\ t \in request[d]
    /\ \A u \in request[d] : t <= u
    /\ owner[t] /= Null
    /\ waiting' = [waiting EXCEPT ![d] = t]
    /\ UNCHANGED <<state, current, runq, need_resched,
                   owner, held, request, irq>>

AcquireWait(d, t) ==
    /\ irq[d] = "none"
    /\ waiting[d] = t
    /\ owner[t] = Null
    /\ owner' = [owner EXCEPT ![t] = d]
    /\ held' = [held EXCEPT ![d] = held[d] \cup {t}]
    /\ request' = [request EXCEPT ![d] = request[d] \ {t}]
    /\ waiting' = [waiting EXCEPT ![d] = Null]
    /\ UNCHANGED <<state, current, runq, need_resched, irq>>

Release(d) ==
    /\ irq[d] = "none"
    /\ waiting[d] = Null
    /\ request[d] = {}
    /\ held[d] /= {}
    /\ owner' = [x \in CPUs |-> IF x \in held[d] THEN Null ELSE owner[x]]
    /\ held' = [held EXCEPT ![d] = {}]
    /\ UNCHANGED <<state, current, runq, need_resched, request, waiting, irq>>

(* A CPU with no lock operation in progress can take a timer interrupt. The
   handler then tries to acquire its own rq_lock; a remote owner can delay it. *)
TriggerIRQ(c) ==
    /\ irq[c] = "none"
    /\ held[c] = {}
    /\ request[c] = {}
    /\ waiting[c] = Null
    /\ irq' = [irq EXCEPT ![c] = "waiting"]
    /\ UNCHANGED <<state, current, runq, need_resched,
                   owner, held, request, waiting>>

IrqAcquire(c) ==
    /\ irq[c] = "waiting"
    /\ owner[c] = Null
    /\ owner' = [owner EXCEPT ![c] = c]
    /\ held' = [held EXCEPT ![c] = {c}]
    /\ irq' = [irq EXCEPT ![c] = "holding"]
    /\ UNCHANGED <<state, current, runq, need_resched, request, waiting>>

IrqTick(c) ==
    /\ irq[c] = "holding"
    /\ owner[c] = c
    /\ need_resched' = [need_resched EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<state, current, runq, owner, held, request, waiting, irq>>

IrqRelease(c) ==
    /\ irq[c] = "holding"
    /\ owner[c] = c
    /\ owner' = [owner EXCEPT ![c] = Null]
    /\ held' = [held EXCEPT ![c] = {}]
    /\ irq' = [irq EXCEPT ![c] = "none"]
    /\ UNCHANGED <<state, current, runq, need_resched, request, waiting>>

(* A local or remote CPU can create a task while holding the target CPU's
   rq_lock. This is the model's equivalent of enqueue/wake on a remote CPU. *)
CreateBy(d, t) ==
    /\ state[t] = "new"
    /\ CanAct(d, Affinity(t))
    /\ state' = [state EXCEPT ![t] = "ready"]
    /\ runq' = [runq EXCEPT ![Affinity(t)] = runq[Affinity(t)] \cup {t}]
    /\ need_resched' = [need_resched EXCEPT ![Affinity(t)] = TRUE]
    /\ UNCHANGED <<current, owner, held, request, waiting, irq>>

WakeBy(d, t) ==
    /\ state[t] = "blocked"
    /\ CanAct(d, Affinity(t))
    /\ state' = [state EXCEPT ![t] = "ready"]
    /\ runq' = [runq EXCEPT ![Affinity(t)] = runq[Affinity(t)] \cup {t}]
    /\ need_resched' = [need_resched EXCEPT ![Affinity(t)] = TRUE]
    /\ UNCHANGED <<current, owner, held, request, waiting, irq>>

Dispatch(c, t) ==
    /\ current[c] = Null
    /\ t \in runq[c]
    /\ LocalReady(c)
    /\ current' = [current EXCEPT ![c] = t]
    /\ runq' = [runq EXCEPT ![c] = runq[c] \ {t}]
    /\ state' = [state EXCEPT ![t] = "running"]
    /\ need_resched' = [need_resched EXCEPT ![c] = FALSE]
    /\ UNCHANGED <<owner, held, request, waiting, irq>>

Preempt(c) ==
    /\ current[c] /= Null
    /\ need_resched[c]
    /\ LocalReady(c)
    /\ state[current[c]] = "running"
    /\ state' = [state EXCEPT ![current[c]] = "ready"]
    /\ runq' = [runq EXCEPT ![c] = runq[c] \cup {current[c]}]
    /\ current' = [current EXCEPT ![c] = Null]
    /\ need_resched' = [need_resched EXCEPT ![c] = FALSE]
    /\ UNCHANGED <<owner, held, request, waiting, irq>>

YieldCurrent(c) ==
    /\ current[c] /= Null
    /\ LocalReady(c)
    /\ state[current[c]] = "running"
    /\ state' = [state EXCEPT ![current[c]] = "ready"]
    /\ runq' = [runq EXCEPT ![c] = runq[c] \cup {current[c]}]
    /\ current' = [current EXCEPT ![c] = Null]
    /\ UNCHANGED <<need_resched, owner, held, request, waiting, irq>>

BlockCurrent(c) ==
    /\ current[c] /= Null
    /\ LocalReady(c)
    /\ state[current[c]] = "running"
    /\ state' = [state EXCEPT ![current[c]] = "blocked"]
    /\ current' = [current EXCEPT ![c] = Null]
    /\ UNCHANGED <<runq, need_resched, owner, held, request, waiting, irq>>

ExitCurrent(c) ==
    /\ current[c] /= Null
    /\ LocalReady(c)
    /\ state[current[c]] = "running"
    /\ state' = [state EXCEPT ![current[c]] = "dead"]
    /\ current' = [current EXCEPT ![c] = Null]
    /\ UNCHANGED <<runq, need_resched, owner, held, request, waiting, irq>>

Next ==
    \/ \E d \in CPUs : \E targets \in SUBSET CPUs : StartRequest(d, targets)
    \/ \E d \in CPUs : \E t \in request[d] : AcquireNext(d, t)
    \/ \E d \in CPUs : \E t \in request[d] : WaitNext(d, t)
    \/ \E d \in CPUs : \E t \in request[d] : AcquireWait(d, t)
    \/ \E d \in CPUs : Release(d)
    \/ \E c \in CPUs : TriggerIRQ(c)
    \/ \E c \in CPUs : IrqAcquire(c)
    \/ \E c \in CPUs : IrqTick(c)
    \/ \E c \in CPUs : IrqRelease(c)
    \/ \E d \in CPUs : \E t \in Tasks : CreateBy(d, t)
    \/ \E d \in CPUs : \E t \in Tasks : WakeBy(d, t)
    \/ \E c \in CPUs : \E t \in Tasks : Dispatch(c, t)
    \/ \E c \in CPUs : Preempt(c)
    \/ \E c \in CPUs : YieldCurrent(c)
    \/ \E c \in CPUs : BlockCurrent(c)
    \/ \E c \in CPUs : ExitCurrent(c)

Spec == Init /\ [][Next]_vars

=============================================================================
