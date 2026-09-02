# MosaicXEC CPU performance targets

MosaicXEC targets JIT-class execution without runtime-generated executable CPU memory. Performance claims must distinguish **raw dynamic XIR/s**, **aggregate raw XIR/s** across multiple real contexts, and **source-equivalent** throughput where XIR itself is not executed.

## Validated M4 results

Physical device/build used for the current reference measurements:

- iPad Pro 11-inch M4, `iPad16,3`;
- iPadOS 27.0 build `24A5430a`;
- AppleClang 17.0.0, iOS arm64 Release `-O3`;
- ThinLTO enabled;
- 500 warmups / 5,000 samples;
- result memoization disabled;
- 256 source XIR, 256 optimized fast operations, `elided = 0`, `folded = 0`;
- semantic cross-check and checksum validation passed.

Validated p50 results at commit `15024789ab81d7503bc991b05327f3920f42d154`:

| Tier | Contexts | p50 | Classification | Throughput |
| --- | ---: | ---: | --- | ---: |
| replicated-8 | 1 | 183.59 ns | raw dynamic | **1.394 B XIR/s** |
| canonical AOT pinned | 1 | 46.88 ns | raw dynamic | **5.461 B XIR/s** |
| canonical AOT NEON x2 | 2 | 83.00 ns | aggregate raw dynamic | **6.169 B XIR/s** |
| resident canonical AOT x2 | 2 | 119.14 ns | aggregate raw dynamic | **4.297 B XIR/s** |

The native-reference suite measured the same 256-operation recurrence in one executable/run:

| Tier | p50 | Classification | Throughput |
| --- | ---: | --- | ---: |
| replicated-8 | 182.94 ns | raw dynamic | 1.399 B/s |
| canonical AOT pinned | 48.83 ns | raw dynamic | **5.243 B/s** |
| native AOT guarded | 42.31 ns | source-equivalent | **6.050 B/s** |

On this fully covered recurrence, canonical XEC has **1.154x native latency** and **86.66% of the native-AOT throughput**. This is a kernel-level result, not a whole-application JIT comparison.

## Milestones

- **M1 — 500M raw XIR/s:** achieved.
- **M2 — 1B raw XIR/s:** achieved.
- **M3 — 1.5B-class replicated dispatch:** achieved on the strict Release benchmark.
- **M4 — 5B raw single-context canonical execution:** achieved and validated.
- **M5 — within 20% of native-AOT on a fully covered hot region:** achieved; current throughput gap is about 13.3%.
- **M6 — broad canonical kernel coverage:** active work.
- **M7 — validated mixed ALU/memory/control trace:** active work.
- **M8 — 80–90% hot-execution canonical coverage on real guest workloads:** next application-level target.
- **M9 — comparable real DBT/JIT benchmark:** required before making application-level JIT parity claims.

## The 10B target

**10B is a stretch peak target, not the primary application metric.**

For the current 256-operation serial recurrence, 10B single-context would require about **25.6 ns** per semantic execution, faster than the measured guarded native-AOT reference at 42.31 ns. Therefore the same serial workload cannot reasonably reach 10B merely by removing more XEC dispatch overhead. It would require stronger semantic specialization, exploitable parallelism, a different workload, or a faster native ceiling.

For two real contexts, 10B aggregate requires about **51.2 ns for 512 dynamic XIR**. The validated canonical NEON x2 path is 83 ns, so the remaining gap is roughly 1.62x. Wider batching, lower entry/state cost and additional independent execution resources can make 10B aggregate a legitimate research target, but it must never be confused with single-context application throughput.

The roadmap therefore optimizes for **coverage-weighted application throughput**, not a synthetic headline.

## Current execution hierarchy

```text
frontend / translator
        |
        v
       XIR
        |
        v
validated + optimized prepared program
        |
        +--> canonical AOT kernel hit
        |       zero per-XIR dispatch
        |       pinned live-ins/temporaries
        |       optional NEON context lanes
        |
        +--> dispatchless dataflow wave
        |
        +--> replicated-8
        |
        +--> baseline memory/control path
```

A canonical miss must not force an entire trace onto the slow path. `XECExecutionEngine` segments execution, enters a canonical kernel when one is available, executes only the uncovered gap through a fallback tier, and can re-enter a later canonical kernel.

## Coverage is now the primary optimization problem

The 5B result shows that covered kernel execution is already close to the measured native ceiling. The main question is therefore:

> How much dynamically hot guest work can XEC map into precompiled canonical kernels?

`XECCanonicalCoverage` provides data-only motif discovery. It reports current AOT coverage and repeated canonical motifs that are not yet in the signed catalog. Candidates are ranked so catalog growth can be driven by observed structure rather than opcode cartesian products.

The intended loop is:

```text
real guest traces
      |
      v
canonical structural profiling
      |
      v
uncovered repeated motifs + dynamic hotness
      |
      v
bounded signed AOT catalog
      |
      v
higher hot-path coverage
```

Static operation count is only the first signal. The next iteration should weight candidates with existing profiler/trace execution evidence instead of creating a separate profiling subsystem.

## Mixed-emulator-trace gate

`mosaicxec-mixed-trace-bench` is the first coverage-oriented benchmark. Its 256-XIR workload deliberately combines:

- 240 XIR in canonical `Recurrence8` regions;
- load/store operations;
- address/state interaction;
- compare/conditional branch boundaries;
- a terminal halt.

The prepared engine must execute the canonical segments, leave them for the 16 uncovered memory/control XIR, and re-enter later kernels while remaining byte-for-byte equivalent to the replicated reference. The benchmark reports both performance and actual canonical/fallback instruction counts.

This is still synthetic. Real x86-64 traces from MosaicX86-64 are the next source of coverage evidence.

## JIT migration surface

Performance is not useful if every consumer must understand XEC internals. The intended integration model is now:

```text
old JIT                         XEC
--------------------------      --------------------------------
emit host machine code          lower guest work to XIR
finalize code block             prepare / publish XIR
store function pointer          store opaque program handle
call function pointer           execute prepared handle
invalidate code cache           guest generation invalidates handle
```

The C++ `XECExecutionEngine` owns validation, optimized-plan caching, canonical admission, wave planning and fallback selection.

The C `XECJITBridge` exposes stable XIR/status enums plus `PublishXIR`, `BindProgram`, `ExecuteProgram` and `ReleaseProgram`. Binding a handle to a logical executable guest region connects it to the existing Virtual-JIT generation system: dirty/protection/unregister mutations invalidate overlapping prepared handles automatically.

No API returns an executable host pointer and no runtime host code generation is introduced.

## Next optimization order

1. validate the new prepared/hybrid execution contracts on AppleClang;
2. run `mosaicxec-mixed-trace-bench` on the M4;
3. feed real MosaicX86-64 hot traces into canonical coverage analysis;
4. rank uncovered motifs by **dynamic executions × operations covered**, reusing existing profiler evidence;
5. add only high-value motifs to the bounded signed catalog;
6. add canonical kernels for common address-generation/load-store patterns where semantics allow it;
7. preserve pinned state across adjacent compatible canonical regions to reduce entry/writeback cost;
8. extend guarded trace kernels across predictable branches and side exits;
9. measure weighted whole-trace throughput against native-AOT and a comparable DBT/JIT;
10. only then evaluate application-level JIT parity.

## Measurement rules

Every performance result must report:

- full commit SHA and build configuration;
- source XIR and optimized fast-operation counts;
- folded/elided counts;
- raw vs aggregate raw vs source-equivalent classification;
- context/lane count;
- canonical kernel kind and coverage;
- canonical vs fallback dynamic instruction counts;
- p50/p95/p99 and min/max;
- backend/fallback information;
- independent semantic validation and checksum status.

Equivalent/memoized work must never be labeled raw throughput. Aggregate multi-context throughput must never be labeled single-context throughput.

## What JIT parity means

XEC should not claim universal superiority over an optimizing JIT. A JIT can synthesize a new native trace for arbitrary hot guest code; stock-iOS XEC must select from executable code that was compiled and signed before launch.

The application-level parity target is therefore:

- high hot-trace canonical coverage;
- low transition cost between covered and uncovered work;
- competitive memory/control handling;
- register-state residency across adjacent regions;
- measured mixed/real workloads within a small gap of a comparable native/JIT reference.

The validated canonical recurrence demonstrates that **AOT-only covered execution can already be JIT-class in kernel throughput**. The remaining work is making that property broad rather than exceptional.
