--------------------------- MODULE Spinlock ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS CPUs

Null == 0
Modes == {"none", "plain", "irq"}
CPUStates == {"idle", "spinning", "holding"}

VARIABLES owner, state, mode, irq_disabled, irq_saved, preempt_disabled

vars == <<owner, state, mode, irq_disabled, irq_saved, preempt_disabled>>

TypeOK ==
    /\ owner \in {Null} \cup CPUs
    /\ state \in [CPUs -> CPUStates]
    /\ mode \in [CPUs -> Modes]
    /\ irq_disabled \in [CPUs -> BOOLEAN]
    /\ irq_saved \in [CPUs -> BOOLEAN]
    /\ preempt_disabled \in [CPUs -> BOOLEAN]

HoldingMatchesOwner ==
    /\ \A c \in CPUs : state[c] = "holding" => owner = c
    /\ owner /= Null => (owner \in CPUs /\ state[owner] = "holding")
    /\ \A c \in CPUs : state[c] = "spinning" => owner /= c

PreemptInvariant ==
    \A c \in CPUs : preempt_disabled[c] = (state[c] /= "idle")

ModeInvariant ==
    /\ \A c \in CPUs : state[c] = "idle" => mode[c] = "none"
    /\ \A c \in CPUs : (mode[c] = "irq" /\ state[c] /= "idle") => irq_disabled[c]

IrqDisabledType ==
    \A c \in CPUs : irq_saved[c] \in BOOLEAN

Init ==
    /\ owner = Null
    /\ state = [c \in CPUs |-> "idle"]
    /\ mode = [c \in CPUs |-> "none"]
    /\ irq_disabled = [c \in CPUs |-> FALSE]
    /\ irq_saved = [c \in CPUs |-> FALSE]
    /\ preempt_disabled = [c \in CPUs |-> FALSE]

(* kt_spin_lock(): disable preemption, then try the atomic exchange. *)
LockPlain(c) ==
    /\ state[c] = "idle"
    /\ preempt_disabled' = [preempt_disabled EXCEPT ![c] = TRUE]
    /\ mode' = [mode EXCEPT ![c] = "plain"]
    /\ IF owner = Null
       THEN /\ owner' = c
            /\ state' = [state EXCEPT ![c] = "holding"]
       ELSE /\ state' = [state EXCEPT ![c] = "spinning"]
            /\ UNCHANGED owner
    /\ UNCHANGED <<irq_disabled, irq_saved>>

(* kt_spin_lock_irqsave(): save local IRQ state, disable IRQ, then spin. *)
LockIrq(c) ==
    /\ state[c] = "idle"
    /\ irq_saved' = [irq_saved EXCEPT ![c] = irq_disabled[c]]
    /\ irq_disabled' = [irq_disabled EXCEPT ![c] = TRUE]
    /\ preempt_disabled' = [preempt_disabled EXCEPT ![c] = TRUE]
    /\ mode' = [mode EXCEPT ![c] = "irq"]
    /\ IF owner = Null
       THEN /\ owner' = c
            /\ state' = [state EXCEPT ![c] = "holding"]
       ELSE /\ state' = [state EXCEPT ![c] = "spinning"]
            /\ UNCHANGED owner
    /\ UNCHANGED <<irq_saved>>

(* The atomic exchange succeeds when the owner has released. *)
SpinAcquire(c) ==
    /\ state[c] = "spinning"
    /\ owner = Null
    /\ owner' = c
    /\ state' = [state EXCEPT ![c] = "holding"]
    /\ UNCHANGED <<mode, irq_disabled, irq_saved, preempt_disabled>>

UnlockPlain(c) ==
    /\ state[c] = "holding"
    /\ owner = c
    /\ mode[c] = "plain"
    /\ owner' = Null
    /\ state' = [state EXCEPT ![c] = "idle"]
    /\ mode' = [mode EXCEPT ![c] = "none"]
    /\ preempt_disabled' = [preempt_disabled EXCEPT ![c] = FALSE]
    /\ UNCHANGED <<irq_disabled, irq_saved>>

UnlockIrq(c) ==
    /\ state[c] = "holding"
    /\ owner = c
    /\ mode[c] = "irq"
    /\ owner' = Null
    /\ state' = [state EXCEPT ![c] = "idle"]
    /\ mode' = [mode EXCEPT ![c] = "none"]
    /\ preempt_disabled' = [preempt_disabled EXCEPT ![c] = FALSE]
    /\ irq_disabled' = [irq_disabled EXCEPT ![c] = irq_saved[c]]
    /\ UNCHANGED irq_saved

Next ==
    \/ \E c \in CPUs : LockPlain(c)
    \/ \E c \in CPUs : LockIrq(c)
    \/ \E c \in CPUs : SpinAcquire(c)
    \/ \E c \in CPUs : UnlockPlain(c)
    \/ \E c \in CPUs : UnlockIrq(c)

Spec == Init /\ [][Next]_vars

=============================================================================
