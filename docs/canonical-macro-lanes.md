# Canonical macro-lanes

MosaicXEC uses hierarchical CPU parallelism to scale aggregate canonical throughput without increasing the register pressure of the already-validated x8 NEON kernel.

## Validated multi-vector baseline

Physical M4 validation, Release arm64 `-O3` + ThinLTO, 500 warmups / 5,000 samples:

| Tier | Contexts | NEON vectors | p50 | Aggregate raw XIR/s |
| --- | ---: | ---: | ---: | ---: |
| canonical scalar | 1 | 0 | 51.44 ns | 4.977 B |
| canonical batch x2 | 2 | 1 | 78.77 ns | 6.500 B |
| canonical batch x4 | 4 | 2 | 90.50 ns | 11.315 B |
| canonical batch x8 | 8 | 4 | 114.58 ns | **17.874 B** |

The x8 assembly audit found four genuinely interleaved NEON vectors, no q-register spill/reload in the hot recurrence loop, state loads concentrated at entry, state stores concentrated at exit, and PC/step bookkeeping outside the arithmetic loop. This makes x8 the current per-core/per-execution-domain throughput width rather than automatically widening the same kernel to x16 and risking register pressure.

These are **aggregate raw dynamic XIR/s across real independent contexts**. They are not single-context throughput.

## First validated macro-lane result

At commit `892311f2b835dfd76a9f8a3f95c941327fd3948c`, after fixing the first-dispatch epoch race, the original four-worker macro implementation validated correctly on the iPad Pro M4:

| Tier | Contexts | p50 | Aggregate raw XIR/s |
| --- | ---: | ---: | ---: |
| direct canonical x8, 32 waves | 8 | 3916 ns | **16.735 B** |
| macro x1 | 8 | 10708 ns | 6.120 B |
| macro x2 | 16 | 11458 ns | 11.439 B |
| macro x4 | 32 | 11417 ns | **22.961 B** |
| macro x4, single wave | 32 | 958 ns | 8.551 B |

Internal macro scaling was strong: x2 reached about 1.9x and x4 about 3.8x versus macro x1, with roughly 0.9 x4 parallel efficiency. The important bottleneck was the baseline itself: macro x1 preserved only about 36.6% of the direct x8 throughput, so x4 delivered only about 1.37x the end-to-end throughput of direct x8 despite scaling well relative to the delegated x1 path.

That result identifies thread delegation/scheduling as a control-plane bottleneck rather than a failure of the x8 kernel or peer parallelism.

## Current hierarchy: caller-inline lane zero

The next iteration keeps the validated direct x8 execution domain inside the macro hierarchy:

```text
64-bit NEON lane
      |
      v
2 contexts / NEON128 vector
      |
      v
1/2/3/4 interleaved vectors
      |
      v
canonical batch x2/x4/x6/x8
      |
      v
macro execution
      |
      +---- lane 0: caller thread, inline x8
      +---- lane 1: persistent worker, x8
      +---- lane 2: persistent worker, x8
      +---- lane 3: persistent worker, x8
      |
      v
up to 32 simultaneous contexts
```

For macro x1 there is no worker epoch or thread handoff at all: lane zero executes through the same canonical x8 executor on the calling thread. For x2-x4, XEC publishes the peer epoch first and then executes lane zero inline so the caller and persistent workers overlap.

On Apple platforms the three peer workers explicitly adopt the pool creator thread's QoS class using public pthread QoS APIs. Result slots are cache-line separated so caller and peer completion do not introduce avoidable false sharing.

A linear extrapolation from the validated M4 x8 result still gives roughly 71.5 B aggregate raw XIR/s for four perfectly scaling x8 macro-lanes. That remains a **ceiling hypothesis, not a benchmark result**.

## `XECCanonicalMacroLanePool`

`XECCanonicalMacroLanePool` exposes four logical macro-lanes implemented as one caller-inline lane plus three persistent CPU workers. Worker threads are created once, not once per XIR region or batch.

Two wait policies are available:

- `Park`: default embedding mode; peer workers sleep while idle.
- `Spin`: saturated-throughput mode; peer workers remain active between epochs to minimize wake latency. This mode deliberately consumes CPU while the pool is alive and should be selected only for bounded throughput windows.

The pool serializes dispatches per instance. Independent scheduling domains can own independent pools.

## Safety/admission rule

The macro-lane implementation remains intentionally **canonical-only**.

Before publishing peer work, XEC proves that every submitted batch can consume the complete requested instruction budget using enabled canonical AOT regions. A partial budget, uncovered region, helper boundary or fallback requirement is rejected before any worker starts.

This matters because parallel fallback over shared guest memory would require explicit memory ownership/hazard handling. Future memory-capable macro-lanes should reuse `XIRMemoryFootprint`, `XECMemoryHazardTracker` and `XECInFlightOwnership` rather than weakening the canonical-only admission rule.

## Benchmark methodology

`mosaicxec-canonical-macro-bench` now measures:

- direct canonical x8, sustained;
- macro x1 / 8 contexts;
- macro x2 / 16 contexts;
- macro x3 / 24 contexts;
- macro x4 / 32 contexts;
- macro x4 single-wave.

x3 is intentional: the best macro width can depend on the performance-core resources currently available to the process. XEC should eventually choose x1/x2/x3/x4 from measured cost evidence instead of assuming x4 is universally optimal.

The sustained case uses 32 independent x8 waves per macro-lane per dispatch. State setup and checksum computation occur outside the timed region. Canonical prevalidation, peer epoch publication where needed, caller-inline execution, worker execution, synchronization and completion are inside the timed region.

Every measured sample is checked against an independent direct semantic recurrence using distinct inputs. The numerator is the exact number of real dynamic XIR completed by the active contexts. No throughput result is obtained by summing separately timed workers.

The benchmark must report:

- p50/p95/p99 plus min/max;
- exact active macro-lane count;
- waves per macro-lane;
- dynamic XIR per dispatch;
- aggregate raw XIR/s;
- x2/x3/x4 speedup versus macro x1;
- x3/x4 parallel efficiency;
- macro-layer throughput fraction versus direct x8;
- semantic/checksum validity;
- exact source commit and build configuration.

The key regression metric for the caller-inline change is `macroLayerThroughputFractionOfDirectX8`: macro x1 should move close to the direct x8 baseline. Only after that baseline is restored do x2/x3/x4 results represent meaningful whole-layer scaling.

## Next scaling layer

Do not automatically interpret successful x4 macro-lane scaling as a reason to create an x16 NEON kernel. The preferred next steps are workload-driven:

1. select x1/x2/x3/x4 using existing context-count cost evidence;
2. canonical-kernel queues that coalesce contexts by stable canonical identity even when guest PCs differ;
3. persistent macro-lane residency across consecutive compatible kernels;
4. work stealing between CPU macro-lanes;
5. memory-aware concurrent admission using existing footprint/ownership analysis;
6. only then evaluate additional macro-lanes or other execution resources.

The design goal is scalable utilization of the SoC, not a fixed headline width.
