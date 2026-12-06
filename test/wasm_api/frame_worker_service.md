# Deterministic per-frame Wasm workers

A service owns a private Wasm store for its lifetime. Its `run_frame` export returns after each simulation tick. The store, including its memory and globals, survives between calls. The existing [`Reuse` instance mode](../../rts/wasm/docs/recoil_wasm_synced_jobs.md#instance-modes) caches instances by thread and export and can discard them. Ordinary jobs still produce their result from their current input alone.

| When | Simulation thread | Worker |
| --- | --- | --- |
| During frame F | Accept tick-stamped messages in synced call order. | |
| End of F | Seal each service's inbox and dispatch its one call. An empty inbox still produces a tick. | Run `run_frame(F, inbox, stop)` with exclusive access to that service's store. Drain the whole inbox in order. |
| Start of F+1 | Join all due calls, then publish their results in service creation order. Frame F+1 can use those results when building its inbox. | |

Neither client thread count nor worker completion order changes which messages are consumed or when results become visible. The callback derives its work from the entire sealed inbox and its previous state. A slower machine waits longer at the join. An oversized inbox fails admission with a deterministic error before dispatch. If existing deterministic Wasm fuel is enabled, exhaustion can fail the simulation at the barrier. A host wall-clock deadline must never select a partial result.

`stop` is part of the sealed tick. The worker consumes its final inbox, publishes the final output at the next barrier, and releases its store. Module unload joins in-flight work before disposal and cancels owner callbacks, as with deferred jobs. Service IDs, inbox order, stop and output visibility come entirely from synced events. If a service traps or its runtime fails, the engine must stop before publishing any result from that batch. A warm service store cannot safely retry a partially executed call.

## Proof

[`frame_worker_service.cpp`](frame_worker_service.cpp) drives two independent stores. [`frame_worker_service.wat`](frame_worker_service.wat) increments a tick counter and folds all messages into a persistent, order-sensitive state. The test checks frozen input, oversized and duplicate packet rejection, early and duplicate publication, an empty tick, and two different stop frames. It compares exact results and publication order for serial A then B, serial B then A, and two worker threads forced to complete B before A. The latter schedule also alternates between the pool-like worker threads and the coordinator, exercising the same store on different host threads across calls.

Run from the engine checkout with a Wasmtime 42.0.1 C API installation. Set `RECOIL_WASMTIME_C_API` to the directory containing `include/` and `lib/`, and `FRAME_WORKER_RUN` to an existing scratch directory.

```sh
c++ -std=c++20 -Wall -Wextra -Wpedantic -Werror -pthread \
  -isystem "$RECOIL_WASMTIME_C_API/include" test/wasm_api/frame_worker_service.cpp \
  -L"$RECOIL_WASMTIME_C_API/lib" -Wl,-rpath,"$RECOIL_WASMTIME_C_API/lib" -lwasmtime \
  -o "$FRAME_WORKER_RUN/frame_worker_service"
"$FRAME_WORKER_RUN/frame_worker_service" test/wasm_api/frame_worker_service.wat
```

## Engine integration

Recoil already dispatches deferred work through `WasmSyncedJobs::State::Seal()` and waits in `BeginFrame()`. A production service needs its own stable owner and store registry, the ordinary job validation and fuel policies, and a service barrier at the same frame boundary. Start with the seal after `GameFramePost` so every synced event in F can contribute. The service API and owner lifecycle still need engine and multiplayer replay verification.

The fixture copies inbox words to private Wasm memory and returns one result word. It proves the lifecycle and ordering. For a cross-frame shared-memory path, each service can read an immutable input epoch and write to its own result range. The main module may read those outputs or recycle their storage after the barrier. That path needs separate ownership and lifetime checks since the main module is allowed to run while these workers execute. A first game use would benefit most where a worker retains useful state between calls, such as an index it can update with deltas. Measure state transfer and join wait against a deferred pure job that receives the same inputs.
