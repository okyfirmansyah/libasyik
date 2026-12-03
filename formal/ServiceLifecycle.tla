------------------------- MODULE ServiceLifecycle -------------------------
(***************************************************************************)
(* asyik::service: execute(), stop() and run()'s shutdown sequence.        *)
(* Code: include/libasyik/service.hpp (execute, stop), src/service.cpp     *)
(* (run). Update this spec when they change; README.md maps the labels.    *)
(*                                                                         *)
(* Abstractions:                                                           *)
(*  - The channel is a bounded queue with close(). The service object, and *)
(*    so the channel, outlives run(): nothing is settled by destroying it. *)
(*  - Fibers of the service interleave at any label, a superset of what    *)
(*    the cooperative scheduler can do.                                    *)
(*  - run()'s 500ms deadlines expire only when no fiber can make progress  *)
(*    (Stuck): tasks that merely need longer are outside this model.       *)
(*  - A task fails its future by an exception as well as by finishing.     *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
  QCap,            \* usable capacity of the task queue
  Root,            \* tasks submitted from other threads
  Kind,            \* task -> "plain" | "io" | "loop" | "nested" | "stop"
  DiscardQueued,   \* run() discards tasks left in the queue after closing it
  RestartInDrain   \* the drain phases restart() a stopped io_context

CONSTANTS Child    \* the task a "nested" task execute()s and waits for

Tasks == Root \cup {Child}

(* --algorithm ServiceLifecycle
variables
  queue = <<>>, closed = FALSE, stopped = FALSE, schedStop = FALSE,
  stopOnComplete \in BOOLEAN,
  count = 0,                       \* execute_task_count
  active = 0,                      \* active_fiber_count
  st = [t \in Tasks |-> "new"],    \* the task and its future
  io = [t \in Tasks |-> "none"],   \* the asio operation a task waits for
  ioStopped = FALSE,               \* io_context::stopped()
  joined = FALSE;                  \* the dispatcher fiber has ended

define
  Settled(t) == st[t] \in {"done", "broken"}
  Running == {t \in Tasks : st[t] \in {"popped", "running"}}
  IoPending == {t \in Tasks : io[t] \in {"wait", "ready"}}
  \* t cannot continue, whatever the other fibers do
  StuckTask(t) ==
    /\ st[t] = "running"
    /\ CASE Kind[t] = "loop"   -> ~schedStop
         [] Kind[t] = "nested" -> st[Child] = "queued" /\ joined
         [] Kind[t] = "io"     -> io[t] = "ready" /\ ioStopped /\ ~RestartInDrain
         [] OTHER              -> FALSE
  Stuck == \A t \in Running : StuckTask(t)
end define;

macro poll() begin
  if ~ioStopped then
    io := [t \in Tasks |-> IF io[t] = "ready" THEN "done" ELSE io[t]];
    ioStopped := {t \in Tasks : io[t] = "wait"} = {};
  end if;
end macro;

macro drain_poll() begin
  if ~ioStopped \/ RestartInDrain then
    io := [t \in Tasks |-> IF io[t] = "ready" THEN "done" ELSE io[t]];
    ioStopped := {t \in Tasks : io[t] = "wait"} = {};
  end if;
end macro;

macro push(t) begin
  await closed \/ Len(queue) < QCap;
  if closed then
    st[t] := "broken";             \* the task, and its promise, is destroyed
  else
    queue := Append(queue, t);
    st[t] := "queued";
  end if;
end macro;

\* another thread calling execute(...).get(), or stop()
fair process client \in {<<"client", t>> : t \in Root}
begin
C1: count := count + 1;
C2: push(self[2]);
C3: await Settled(self[2]);
end process;

\* completes asio operations
fair process kernel = <<"kernel", "">>
begin
K: while TRUE do
     with t \in {x \in Tasks : io[x] = "wait"} do io[t] := "ready"; end with;
   end while;
end process;

\* the fiber that pops tasks and starts a fiber for each
fair process dispatcher = <<"dispatcher", "">>
begin
D1: if stopped then goto D3; end if;
D2: await queue # <<>> \/ closed;
    if queue # <<>> then
      active := active + 1;
      st[Head(queue)] := "popped";
      queue := Tail(queue);
      goto D1;
    end if;
D3: joined := TRUE;
end process;

\* a task's fiber
fair process fiber \in {<<"fiber", t>> : t \in Tasks}
begin
F1: await st[self[2]] = "popped";
    st[self[2]] := "running";
F2: if Kind[self[2]] = "stop" then
      stopped := TRUE;
    elsif Kind[self[2]] = "io" then
      io[self[2]] := "wait";
    elsif Kind[self[2]] = "nested" then
      count := count + 1;
    end if;
F3: if Kind[self[2]] = "nested" then push(Child); end if;
F4: await /\ Kind[self[2]] = "io" => io[self[2]] = "done"
          /\ Kind[self[2]] = "loop" => schedStop
          /\ Kind[self[2]] = "nested" => Settled(Child);
    st[self[2]] := "done";
    count := count - 1;
    active := active - 1;
end process;

\* the main fiber: service::run()
fair process main = <<"main", "">>
variable i = 0;
begin
M1: while ~stopped /\ (~stopOnComplete \/ count > 0) do
      poll();
M2:   if ~stopped /\ (~stopOnComplete \/ count > 0) then
        ioStopped := FALSE;
      end if;
    end while;
M3: closed := TRUE;
P1: while i < 2 do drain_poll(); i := i + 1; end while;
J1: await joined;                  \* fb.join()
J2: if DiscardQueued then
      st := [t \in Tasks |-> IF st[t] = "queued" THEN "broken" ELSE st[t]];
      queue := <<>>;
    end if;
P2a: while active > 0 /\ ~Stuck do drain_poll(); end while;
P2b: if active > 0 then
       schedStop := TRUE;
P2c:   while active > 0 /\ ~Stuck do drain_poll(); end while;
     end if;
R: skip;                           \* run() returns
end process;

end algorithm; *)
\* BEGIN TRANSLATION
\* END TRANSLATION

RunReturned == pc[<<"main", "">>] = "Done"

CounterMatches == active = Cardinality(Running)
QueueBounded == Len(queue) <= QCap
\* No fiber survives run(): it would use the io_context after it is destroyed.
NoFiberLeft == RunReturned => active = 0

\* run() returns once stop() was executed, or all work is done.
RunTerminates == (stopped \/ closed) ~> RunReturned
\* Every accepted execute() future gets a value or an exception. (A "stop" task
\* is among Root, so every run ends.)
EveryFutureSettles == \A t \in Tasks : (st[t] = "queued") ~> Settled(t)
============================================================================
