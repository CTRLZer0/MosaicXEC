# MosaicXEC integration

MosaicXEC is an AOT-only heterogeneous execution backend. Frontends lower work to XIR; XEC owns validation, preparation, backend selection and execution. No public API returns an executable host pointer and no runtime host-code generation is required.

## Preferred embedding surface

For new runtimes and emulators, use `XECExecutionEngine` rather than binding directly to individual execution tiers.

```cpp
#include <mosaic/exec/XECExecutionEngine.h>

mosaic::exec::XECExecutionEngine engine;
mosaic::exec::XECPreparedProgram program;
std::string diagnostic;

if (!engine.prepare(xir, program, diagnostic)) {
    // Translation/preparation failure.
}

mosaic::exec::XECMachineState state{};
auto result = engine.execute(program, guestMemory, state, instructionBudget);
```

`XECExecutionEngine` owns:

- XIR validation;
- optimized execution-plan caching;
- canonical AOT admission;
- trace-fast segmentation;
- dispatchless-wave planning;
- replicated fallback;
- re-entry into faster tiers after uncovered work.

Correctness must never depend on canonical coverage.

## JIT-style migration

Existing DBT/JIT integrations can map their lifecycle onto `XECJITBridge`:

```text
traditional JIT                 MosaicXEC
---------------------------     ------------------------------
emit host code                  lower guest work to XIR
finalize block                  prepare/publish XIR
store executable pointer        store opaque prepared handle
call host block                 execute prepared handle
invalidate code cache           invalidate guest generation
release code                    release prepared handle
```

The bridge is generation-aware and deliberately does not expose executable memory.

## Emulator boundary

Guest frontends should own:

- instruction decoding;
- guest architectural semantics;
- block/trace identity;
- guest-memory lifetime;
- helper/syscall implementation;
- executable-code invalidation.

They should not encode policy around:

- a particular canonical kernel;
- x8 SIMD topology;
- macro-lane width;
- CPU-vs-Metal choice;
- benchmark-specific recurrence structure.

See `emulator-integration-contract.md` for the frozen PR #6 emulator-facing contract and the first real-emulation benchmark gate.

## Adaptive scheduling

`XECAdaptiveScheduler` is the single scheduling authority. It consumes factual execution evidence and recomputes policy rather than persisting live scheduling decisions.

Backend CPU/Metal timing remains available through the existing adaptive cost model. PR #6 also adds runtime CPU-throughput-shape evidence for canonical x8/macro execution. Shape candidates are compared by normalized nanoseconds per real dynamic XIR, so different macro widths remain comparable.

With insufficient CPU-shape evidence, the scheduler selects conservative `Vector4 x1` rather than guessing a device-specific optimum.

## Persistent evidence

`XECPersistentState` stores stable workload/trace/backend evidence under caller-owned persistent identities. Runtime guest addresses are not persistent identities.

CPU topology/width evidence introduced by PR #6 is intentionally not added to the persistent-state wire format yet. Real emulator traces should establish which shape dimensions remain valid across process restarts, emulator revisions and hardware environments before the format is extended.

## Performance reporting

Always distinguish:

- single-context raw dynamic XIR/s;
- aggregate raw XIR/s across real independent contexts;
- source-equivalent throughput where XIR is not executed directly.

Synthetic canonical throughput is a backend ceiling, not an application-level JIT comparison.
