# MosaicXEC CPU performance status

MosaicXEC targets JIT-class execution without runtime-generated executable CPU memory. Performance claims must keep **single-context raw**, **aggregate raw**, and **source-equivalent** throughput separate.

## Final validated synthetic baseline for PR #6

Physical device/build:

- iPad Pro 11-inch M4, `iPad16,3`;
- iPadOS 27.0 build `24A5430a`;
- arm64 Release `-O3`;
- ThinLTO enabled;
- AppleClang 17;
- 500 warmups / 5,000 samples;
- independent semantic/checksum validation.

The latest physically validated performance HEAD before PR-close integration work is:

`1d84dd28ad66dc76cba962d40dbcae59d4b485a9`

### Canonical CPU

| Tier | Contexts | p50 | Classification | Throughput |
| --- | ---: | ---: | --- | ---: |
| canonical scalar x1 | 1 | 53.38 ns | raw dynamic | 4.7963 B XIR/s |
| canonical NEON x2 | 2 | 77.47 ns | aggregate raw dynamic | 6.6091 B XIR/s |
| canonical NEON x4 | 4 | 91.14 ns | aggregate raw dynamic | 11.2354 B XIR/s |
| canonical NEON x8 | 8 | 113.94 ns | aggregate raw dynamic | **17.9748 B XIR/s** |

### Prepared sustained x8

The bounded `HybridVector3Scalar2` topology (`3V+2S`) was the best sustained x8 mode:

- 32-wave prepared stream: **104.16 ns/wave**;
- aggregate x8 throughput: **19.6628 B raw XIR/s**.

The isolated prepared single-wave measurement includes prepared-call validation/entry cost and is not a replacement for the canonical x8 kernel latency measurement above.

### Macro x3

The best measured hierarchical result is:

- topology: `HybridVector3Scalar2`;
- macro width: `x3`;
- contexts: 24;
- p50 dispatch for 32 waves: **4,292 ns**;
- p50/wave: **134.12 ns**;
- aggregate throughput: **45.8080 B raw XIR/s**.

`45.8080 B` is aggregate throughput across 24 independent contexts. It is never a single-context throughput claim.

The fourth macro lane was not beneficial on this M4 workload. This is why CPU shape selection is now evidence-driven rather than encoded as “use the widest available shape”.

## Mixed trace baseline

The final validated mixed synthetic trace contains 240 canonical XIR plus memory/control work. At the same physical gate:

| Tier | p50 | Classification | Throughput |
| --- | ---: | --- | ---: |
| replicated-8 | 393.89 ns | raw dynamic | 0.6499 B XIR/s |
| hybrid region fallback | 124.34 ns | raw dynamic | 2.0588 B XIR/s |
| prepared trace-fast XEC | **111.98 ns** | raw dynamic | **2.2860 B XIR/s** |
| native-AOT reference | 52.09 ns | source-equivalent | 4.9142 B equivalent/s |

Prepared mixed execution retained:

- `fallbackInstructions = 0`;
- semantic cross-check = true;
- checksum validation = true.

## Current execution hierarchy

```text
frontend / translator
        |
        v
       XIR
        |
        v
XECPreparedProgram
        |
        +--> canonical AOT
        |       zero per-XIR dispatch
        |       optional x8 topology
        |       optional macro throughput shape
        |
        +--> trace-fast
        |
        +--> dispatchless dataflow wave
        |
        +--> replicated fallback
```

Canonical AOT is more specialized than the generic dispatchless tier. A canonical miss does not invalidate the prepared program: XEC can execute uncovered work in another tier and re-enter a later fast segment.

## Adaptive CPU shape policy

`XECAdaptiveScheduler` remains the single scheduling authority. CPU throughput evidence is keyed by:

- workload identity;
- x8 topology;
- macro width;
- batch-depth bucket.

Candidates are compared by **nanoseconds per real dynamic XIR**, not raw dispatch latency. This matters because x3 and x4 complete different amounts of work per parallel wave.

No Apple-M4-specific policy is hardcoded. With insufficient evidence the scheduler returns the conservative `Vector4 x1` shape.

CPU-shape evidence is intentionally runtime-scoped in PR #6. The persistent-state format is not extended with synthetic topology evidence before real emulator workloads establish which dimensions are durable across versions and devices.

## PR #6 completion boundary

PR #6 is no longer a synthetic-record-chasing branch. Its completion criteria are:

1. prepared execution and fallback semantics remain correct;
2. canonical x8 and macro-lane contracts pass;
3. adaptive CPU shape selection is evidence-driven and fail-safe;
4. the emulator-facing API does not require canonical/macro implementation details;
5. documentation records measured results without converting aggregate throughput into single-context claims;
6. full contract regression is green.

Further work on 50 B, 70 ns or 88 B synthetic targets belongs in later performance work only if real emulator traces justify it.

## Next performance phase: real emulation

The next useful benchmark is an emulator/DBT frontend producing real XIR. It should measure:

- guest instructions/s;
- generated XIR per guest block;
- canonical / trace-fast / dispatchless / replicated dynamic coverage;
- helper and side-exit frequency;
- memory/control cost;
- p50 / p95 / p99 block latency;
- raw dynamic XIR/s;
- comparison with a reference interpreter and a comparable JIT/DBT where permitted.

See `docs/emulator-integration-contract.md` for the intended embedding boundary.

## Measurement rules

Every performance result must report the exact source commit and build configuration. Equivalent/memoized work must never be labeled raw XIR throughput, and aggregate multi-context throughput must never be labeled single-context throughput.
