# Formal models

`ServiceLifecycle.tla` models `asyik::service`: `execute()`, `stop()` and the
shutdown sequence of `run()`. It is written in PlusCal and checked with TLC.

    formal/check.sh        # needs java; downloads tla2tools.jar on first use

## What is checked

| Property | Meaning |
|---|---|
| `EveryFutureSettles` | every accepted task ends with a value or an exception in its future |
| `RunTerminates` | `run()` returns after `stop()`, or when its work is done |
| `NoFiberLeft` | no task fiber is alive when `run()` returns |
| `CounterMatches` | `active_fiber_count` equals the number of live task fibers |

`check.sh` also runs the model with known bugs put back (`DiscardQueued` and
`RestartInDrain` set to FALSE). Those runs must fail.

## Spec to code

| Label | Code |
|---|---|
| `client` C1-C3 | `service::execute()` from another thread, then `future.get()` |
| `dispatcher` D1-D3 | the fiber popping `execute_tasks` in `service::run()` |
| `fiber` F1-F4 | the fiber started for each task (`FiberGuard`) |
| `main` M1-M3 | the `io_service.poll()` loop, `execute_tasks->close()` |
| P1, J1 | phase 1 and `fb.join()` |
| J2 | discarding the tasks left in the queue |
| P2a-P2c | phases 2a and 2b |

When one of these changes, change the spec in the same commit, and add a
switch that puts any new bug back.

## Limits

- It checks the design, not the C++: memory lifetime and data races are for the
  sanitizers (`tools/build_sanitizer_boost.sh`, `LIBASYIK_SANITIZER`).
- 2-3 tasks and a queue of 1-2 per run. Not a proof for larger numbers.
- Shutdown deadlines only expire when nothing can make progress. Tasks that
  take longer than 500ms to stop, or ignore the interrupt, are not modelled.
- Not modelled: the `async()` worker pool, tasks whose own destructor blocks,
  and a service that is destroyed without `run()`.
- Edit only the PlusCal part; `check.sh` regenerates the translation.
