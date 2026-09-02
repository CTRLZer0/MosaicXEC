# Canonical macro-lanes

MosaicXEC uses hierarchical CPU parallelism to scale aggregate canonical throughput without increasing the register pressure of the already-validated x8 NEON kernel.

## Validated multi-vector baseline

Physical M4 validation at commit `a4d2b1b130715b1178439c4d15865a1444df57f1`, Release arm64 `-O3` + ThinLTO, 500 warmups / 5,000 samples:

| Tier | Contexts | NEON vectors | p50 | Aggregate raw XIR/s |
| --- | ---: | ---: | ---: | ---: |
| canonical scalar | 1 | 0 | 48.83 ns | 5.243 B |
| canonical batch x2 | 2 | 1 | 69.67 ns | 7.349 B |
| canonical batch x4 | 4 | 2 | 98.30 ns | 10.417 B |
| canonical batch x8 | 8 | 4 | 114.58 ns | **17.874 B** |

The x8 assembly audit found four genuinely interleaved NEON vectors, no q-register spill/reload in the hot recurrence loop, state loads concentrated at entry, state stores concentrated at exit, and PC/step bookkeeping outside the arithmetic loop. This makes x8 the current per-worker throughput width rather than automatically widening the same kernel to x16 and risking register pressure.

These are **aggregate raw dynamic XIR/s across real independent contexts**. They are not single-context throughput.

## Hierarchy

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
one CPU macro-lane
      |
      +---- macro-lane 0: x8
      +---- macro-lane 1: x8
      +---- macro-lane 2: x8
      +---- macro-lane 3: x8
      |
      v
up to 32 simultaneous contexts
```

A linear extrapolation from the validated M4 x8 result gives roughly 71.5 B aggregate raw XIR/s for four perfectly scaling x8 macro-lanes. That is a **ceiling hypothesis, not a benchmark result**. Actual scaling must include worker coordination, scheduling, cache contention, frequency changes and thermal effects.

## `XECCanonicalMacroLanePool`

`XECCanonicalMacroLanePool` owns four persistent CPU workers. A dispatch publishes one generation to the workers and waits for a fully quiescent completion epoch. Worker threads are created once, not once per XIR region or batch.

Two wait policies are available:

- `Park`: default embedding mode; workers sleep while idle.
- `Spin`: saturated-throughput mode; workers remain active between epochs to minimize wake latency. This mode deliberately consumes CPU while the pool is alive and should be selected only for bounded throughput windows.

The pool serializes dispatches per instance. Independent scheduling domains can own independent pools.

## Safety/admission rule

The first macro-lane implementation is intentionally **canonical-only**.

Before publishing an epoch, XEC proves that every submitted batch can consume the complete requested instruction budget using enabled canonical AOT regions. A partial budget, uncovered region, helper boundary or fallback requirement is rejected before any worker starts.

This matters because parallel fallback over shared guest memory would require explicit memory ownership/hazard handling. Future memory-capable macro-lanes should reuse `XIRMemoryFootprint`, `XECMemoryHazardTracker` and `XECInFlightOwnership` rather than weakening the canonical-only admission rule.

## Benchmark methodology

`mosaicxec-canonical-macro-bench` reports both coordination overhead and sustained scaling.

It measures:

- direct canonical x8, sustained;
- one x8 macro-lane;
- two simultaneous x8 macro-lanes;
- four simultaneous x8 macro-lanes;
- four simultaneous x8 macro-lanes with one wave only.

The sustained case uses 32 independent x8 waves per macro-lane per dispatch. State setup and checksum computation occur outside the timed region. Canonical prevalidation, epoch publication, worker execution, synchronization and completion are inside the timed region.

Every measured sample is checked against an independent direct semantic recurrence using distinct inputs. The numerator is the exact number of real dynamic XIR completed by the active contexts. No throughput result is obtained by summing separately timed workers.

The benchmark must report:

- p50/p95/p99 plus min/max;
- exact active macro-lane count;
- waves per macro-lane;
- dynamic XIR per dispatch;
- aggregate raw XIR/s;
- x2 and x4 speedup versus one macro-lane;
- x4 parallel efficiency;
- macro-layer throughput fraction versus direct x8;
- semantic/checksum validity;
- exact source commit and build configuration.

## Next scaling layer

Do not automatically interpret successful x4 macro-lane scaling as a reason to create an x16 NEON kernel. The preferred next steps are workload-driven:

1. canonical-kernel queues that coalesce contexts by stable canonical identity even when their guest PCs differ;
2. adaptive width selection using the existing context-count cost evidence;
3. persistent macro-lane residency across consecutive compatible kernels;
4. work stealing between CPU macro-lanes;
5. memory-aware concurrent admission using existing footprint/ownership analysis;
6. only then evaluate additional macro-lanes or other execution resources.

The design goal is scalable utilization of the SoC, not a fixed headline width.
