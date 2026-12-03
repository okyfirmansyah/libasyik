------------------------------- MODULE MC -------------------------------
(* Task mixes small enough for exhaustive checking with liveness. Each one *)
(* ends in a stop() from another thread.                                   *)
EXTENDS ServiceLifecycle
RootPlain  == {"plain", "plain2", "stop"}
RootIo     == {"plain", "io", "stop"}
RootNested == {"plain", "nested", "stop"}
RootLoop   == {"io", "loop", "stop"}
MCKind == [t \in Tasks |->
             IF t \in {"plain", "plain2", "child"} THEN "plain" ELSE t]
=========================================================================
