--------------------------- MODULE RWLock ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS Tasks

NoWriter == 0
States == {"idle", "reading", "writing", "reader_wait", "ready_read", "writer_wait", "done"}

VARIABLES readers, writer, pc

vars == <<readers, writer, pc>>

ReaderWaiters == {t \in Tasks : pc[t] = "reader_wait"}
WriterWaiters == {t \in Tasks : pc[t] = "writer_wait"}
ReadingTasks == {t \in Tasks : pc[t] = "reading"}
WritingTasks == {t \in Tasks : pc[t] = "writing"}

TypeOK ==
    /\ readers \in 0..Cardinality(Tasks)
    /\ writer \in {NoWriter} \cup Tasks
    /\ pc \in [Tasks -> States]

ReaderCountInvariant ==
    readers = Cardinality(ReadingTasks)

WriterSlotInvariant ==
    /\ (writer = NoWriter) => (Cardinality(WritingTasks) = 0)
    /\ (writer /= NoWriter) =>
         (writer \in Tasks /\ pc[writer] = "writing" /\
          Cardinality(WritingTasks) = 1)

MutualExclusion ==
    writer /= NoWriter => readers = 0

Init ==
    /\ readers = 0
    /\ writer = NoWriter
    /\ pc = [t \in Tasks |-> "idle"]

(* New reader: only acquire when there is no writer and no waiting writer. *)
ReadAcquire(t) ==
    /\ pc[t] \in {"idle", "ready_read"}
    /\ writer = NoWriter
    /\ WriterWaiters = {}
    /\ readers' = readers + 1
    /\ pc' = [pc EXCEPT ![t] = "reading"]
    /\ writer' = writer

ReadBlock(t) ==
    /\ pc[t] \in {"idle", "ready_read"}
    /\ (writer /= NoWriter \/ WriterWaiters /= {})
    /\ pc' = [pc EXCEPT ![t] = "reader_wait"]
    /\ UNCHANGED <<readers, writer>>

(* A non-final reader can simply leave; the last reader performs dispatch. *)
ReadUnlockMore(t) ==
    /\ pc[t] = "reading"
    /\ readers > 1
    /\ readers' = readers - 1
    /\ pc' = [pc EXCEPT ![t] = "done"]
    /\ UNCHANGED writer

(* Last reader hands the lock directly to a waiting writer. *)
ReadUnlockLastHandoff(t, w) ==
    /\ pc[t] = "reading"
    /\ readers = 1
    /\ w \in WriterWaiters
    /\ readers' = 0
    /\ writer' = w
    /\ pc' = [pc EXCEPT ![t] = "done", ![w] = "writing"]

(* Last reader wakes all waiting readers when no writer is waiting. *)
ReadUnlockLastWake(t) ==
    /\ pc[t] = "reading"
    /\ readers = 1
    /\ WriterWaiters = {}
    /\ ReaderWaiters /= {}
    /\ readers' = 0
    /\ writer' = NoWriter
    /\ pc' = [x \in Tasks |->
        IF x = t THEN "done"
        ELSE IF pc[x] = "reader_wait" THEN "ready_read"
        ELSE pc[x]]

ReadUnlockLastNone(t) ==
    /\ pc[t] = "reading"
    /\ readers = 1
    /\ WriterWaiters = {}
    /\ ReaderWaiters = {}
    /\ readers' = 0
    /\ writer' = NoWriter
    /\ pc' = [pc EXCEPT ![t] = "done"]

(* New writer: only acquire when no reader/writer and no waiting writer. *)
WriteAcquire(t) ==
    /\ pc[t] = "idle"
    /\ writer = NoWriter
    /\ readers = 0
    /\ WriterWaiters = {}
    /\ writer' = t
    /\ pc' = [pc EXCEPT ![t] = "writing"]
    /\ UNCHANGED readers

WriteBlock(t) ==
    /\ pc[t] = "idle"
    /\ (writer /= NoWriter \/ readers > 0 \/ WriterWaiters /= {})
    /\ pc' = [pc EXCEPT ![t] = "writer_wait"]
    /\ UNCHANGED <<readers, writer>>

(* Writer hands off directly to a waiting writer. *)
WriteUnlockHandoff(t, w) ==
    /\ pc[t] = "writing"
    /\ w \in WriterWaiters
    /\ writer' = w
    /\ pc' = [pc EXCEPT ![t] = "done", ![w] = "writing"]
    /\ UNCHANGED readers

(* Writer wakes all waiting readers when no writer is waiting. *)
WriteUnlockWake(t) ==
    /\ pc[t] = "writing"
    /\ WriterWaiters = {}
    /\ ReaderWaiters /= {}
    /\ writer' = NoWriter
    /\ pc' = [x \in Tasks |->
        IF x = t THEN "done"
        ELSE IF pc[x] = "reader_wait" THEN "ready_read"
        ELSE pc[x]]
    /\ UNCHANGED readers

WriteUnlockNone(t) ==
    /\ pc[t] = "writing"
    /\ WriterWaiters = {}
    /\ ReaderWaiters = {}
    /\ writer' = NoWriter
    /\ pc' = [pc EXCEPT ![t] = "done"]
    /\ UNCHANGED readers

Next ==
    \/ \E t \in Tasks : ReadAcquire(t)
    \/ \E t \in Tasks : ReadBlock(t)
    \/ \E t \in Tasks : ReadUnlockMore(t)
    \/ \E t \in Tasks : \E w \in Tasks : ReadUnlockLastHandoff(t, w)
    \/ \E t \in Tasks : ReadUnlockLastWake(t)
    \/ \E t \in Tasks : ReadUnlockLastNone(t)
    \/ \E t \in Tasks : WriteAcquire(t)
    \/ \E t \in Tasks : WriteBlock(t)
    \/ \E t \in Tasks : \E w \in Tasks : WriteUnlockHandoff(t, w)
    \/ \E t \in Tasks : WriteUnlockWake(t)
    \/ \E t \in Tasks : WriteUnlockNone(t)

Spec == Init /\ [][Next]_vars

=============================================================================
