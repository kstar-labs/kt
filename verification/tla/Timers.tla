--------------------------- MODULE Timers ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS Tasks, TickPeriod, MaxTime, MaxDeadline, MaxTicks

ASSUME TickPeriod > 0 /\ MaxTime >= TickPeriod /\ MaxDeadline <= MaxTime

VARIABLES now, nextTick, armed, tickCount, taskWaiting, taskDeadline

vars == <<now, nextTick, armed, tickCount, taskWaiting, taskDeadline>>

TypeOK ==
    /\ now \in 0..MaxTime
    /\ nextTick \in 1..(MaxTime + TickPeriod)
    /\ armed \in 1..(MaxTime + TickPeriod)
    /\ tickCount \in 0..MaxTicks
    /\ taskWaiting \in [Tasks -> BOOLEAN]
    /\ taskDeadline \in [Tasks -> 0..MaxDeadline]

ActiveDeadlines(tw, td) ==
    {d \in {td[t] : t \in Tasks} : \E t \in Tasks : tw[t] /\ td[t] = d}

MinDeadline(tw, td) ==
    IF ActiveDeadlines(tw, td) = {}
    THEN 0
    ELSE CHOOSE d \in ActiveDeadlines(tw, td) :
             \A e \in ActiveDeadlines(tw, td) : d <= e

NextArmed(nt, tw, td) ==
    IF ActiveDeadlines(tw, td) = {}
    THEN nt
    ELSE IF nt <= MinDeadline(tw, td) THEN nt ELSE MinDeadline(tw, td)

NextTickAfter(nt) ==
    IF now >= nt + TickPeriod THEN now + TickPeriod ELSE nt + TickPeriod

(* The hardware timer is always programmed to the earliest of the next 1 kHz
   tick and the earliest active hrtimer deadline. *)
ArmedExact ==
    armed = NextArmed(nextTick, taskWaiting, taskDeadline)

(* A task that is no longer waiting must have reached its deadline, not a
   point before it. *)
NoEarlyExpiry ==
    \A t \in Tasks :
        (~taskWaiting[t] /\ taskDeadline[t] # 0) => now >= taskDeadline[t]

(* Every active hrtimer has a positive deadline and the hardware timer is set
   no later than that deadline. This is the safety part of "no lost deadline";
   liveness still relies on timer delivery. *)
NoLostDeadline ==
    \A t \in Tasks :
        taskWaiting[t] => (taskDeadline[t] > 0 /\ armed <= taskDeadline[t])

Init ==
    /\ now = 0
    /\ nextTick = TickPeriod
    /\ armed = TickPeriod
    /\ tickCount = 0
    /\ taskWaiting = [t \in Tasks |-> FALSE]
    /\ taskDeadline = [t \in Tasks |-> 0]

(* Time advances arbitrarily, including by a long IRQ-disabled window. The
   timer ISR is allowed to be delivered late. *)
Advance ==
    /\ now < MaxTime
    /\ \E t \in (now + 1)..MaxTime : now' = t
    /\ UNCHANGED <<nextTick, armed, tickCount, taskWaiting, taskDeadline>>

SetHrtimer(t, d) ==
    /\ ~taskWaiting[t]
    /\ d > now
    /\ d <= MaxDeadline
    /\ taskWaiting' = [taskWaiting EXCEPT ![t] = TRUE]
    /\ taskDeadline' = [taskDeadline EXCEPT ![t] = d]
    /\ armed' = IF d < armed THEN d ELSE armed
    /\ UNCHANGED <<now, nextTick, tickCount>>

CancelHrtimer(t) ==
    /\ taskWaiting[t]
    /\ taskWaiting' = [taskWaiting EXCEPT ![t] = FALSE]
    /\ taskDeadline' = [taskDeadline EXCEPT ![t] = 0]
    /\ armed' = NextArmed(nextTick, taskWaiting', taskDeadline')
    /\ UNCHANGED <<now, nextTick, tickCount>>

(* A late or on-time timer ISR: expire all due hrtimers, advance at most one
   tick count even if several 1 kHz periods were missed, and re-arm. *)
Fire ==
    /\ now >= armed
    /\ tickCount' = tickCount + (IF now >= nextTick THEN 1 ELSE 0)
    /\ nextTick' =
         IF now >= nextTick THEN NextTickAfter(nextTick) ELSE nextTick
    /\ taskWaiting' = [t \in Tasks |-> taskWaiting[t] /\ taskDeadline[t] > now]
    /\ armed' = NextArmed(nextTick', taskWaiting', taskDeadline)
    /\ UNCHANGED <<now, taskDeadline>>

Next ==
    \/ Advance
    \/ \E t \in Tasks : \E d \in (now + 1)..MaxDeadline : SetHrtimer(t, d)
    \/ \E t \in Tasks : CancelHrtimer(t)
    \/ Fire

Spec == Init /\ [][Next]_vars

=============================================================================
