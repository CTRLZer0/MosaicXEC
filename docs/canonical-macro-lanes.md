# Canonical macro-lanes

MosaicXEC uses hierarchical CPU parallelism to scale aggregate canonical throughput without widening the validated x8 batch until register pressure or host scheduling proves that wider is useful.

## Final validated M4 state

Physical validation used an iPad Pro M4 `iPad16,3`, iPadOS `27.0 / 24A5430a`, arm64 Release `-O3`, ThinLTO and AppleClang 17.

The latest physically validated performance HEAD before PR-close integration work is:

`1d84dd28ad66dc76cba962d40dbcae59d4b485a9`

### Canonical x8

The general canonical batch regression measured:

- x8 p50: **113.94 ns**;
- aggregate raw throughput: **17.9748 B XIR/s**.

The bounded sustained `HybridVector3Scalar2` topology measured:

- 32-wave stream: **104.16 ns/wave**;
- aggregate x8 throughput: **19.6628 B raw XIR/s**.

These are aggregate results across eight independent contexts, not single-context throughput.

## Macro hierarchy

```text
canonical x8 batch
      |
      +---- lane 0: caller-inline
      +---- lane 1: persistent worker
      +---- lane 2: persistent worker
      +---- lane 3: persistent worker
```

Lane zero never pays a mandatory worker handoff. Peer workers use independent epoch/completion domains. Inactive peers park rather than consuming scheduling budget, and Apple workers inherit creator QoS through public APIs.

Exact canonical paths are prepared and cached. Sustained payloads execute as prepared streams so path binding and validation are amortized across many x8 waves.

## Measured width sweet spot

The best validated sustained shape was:

```text
topology = HybridVector3Scalar2
macro width = 3
contexts = 24
waves = 32
p50 dispatch = 4,292 ns
p50 / wave = 134.12 ns
aggregate raw throughput = 45.8080 B XIR/s
```

The fourth macro lane reduced throughput on this workload. Width is therefore a measured scheduling decision, not a monotonic “wider is faster” rule.

The 45.8080 B result is the exact number of real dynamic XIR completed during one wall-clock interval across 24 independent contexts. Worker throughput is never timed separately and summed.

## Adaptive CPU shape selection

`XECAdaptiveScheduler` now accepts runtime CPU-shape evidence keyed by:

- workload identity;
- x8 topology;
- macro width;
- batch-depth bucket.

Each sample records total real dynamic XIR and end-to-end elapsed nanoseconds. Candidates are compared by normalized **nanoseconds per dynamic XIR**, which keeps x3 and x4 comparable even though they complete different amounts of work per dispatch.

There is no M4-specific hardcode. With insufficient evidence the scheduler returns conservative `Vector4 x1`.

CPU-shape evidence is deliberately runtime-scoped in PR #6. The persistent-state wire format remains unchanged until real emulator traces establish which topology dimensions should survive process/device/runtime changes.

## Safety / admission

Macro-lane execution remains canonical-only. Every submitted stream must be provably covered by enabled canonical AOT regions for the complete instruction budget before concurrent execution begins.

Partial budgets, uncovered work or fallback requirements are rejected rather than running unsynchronized fallback over shared guest memory.

Future memory-capable parallel execution must reuse:

- `XIRMemoryFootprint`;
- `XECMemoryHazardTracker`;
- `XECInFlightOwnership`.

## Scope boundary

Macro-lanes and x8 topology selection are internal throughput mechanisms, not the emulator-facing API. Guest frontends should use `XECExecutionEngine` / `XECPreparedProgram` and must remain correct regardless of whether canonical batching is available.

Further synthetic throughput work is intentionally deferred. The next useful optimization decisions should come from real emulator/DBT traces rather than recurrence-only benchmarks.
