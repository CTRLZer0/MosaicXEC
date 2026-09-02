# Emulator integration contract

This document defines the intended embedding boundary for emulators and DBT frontends using MosaicXEC.

## Stable frontend surface

An emulator should treat XEC as a prepared execution backend:

```text
guest decoder / frontend
        |
        v
       XIR
        |
        v
XECExecutionEngine::prepare()
        |
        v
XECPreparedProgram
        |
        v
XECExecutionEngine::execute()
```

The frontend owns guest decode, architectural state construction, guest-memory lifetime and semantic invalidation. XEC owns validation, optimized-plan caching, canonical AOT admission, prepared trace segmentation, dispatchless-wave selection and replicated fallback.

The primary C++ embedding surface is:

- `XECExecutionEngine`
- `XECPreparedProgram`
- `XECPreparedProgramOptions`
- `XECPreparedExecutionTelemetry`
- `XECMachineState`
- `XIRInstruction`

The JIT-migration/C ABI surface is `XECJITBridge`. It provides publish/bind/execute/release semantics and generation-aware invalidation without returning executable host pointers.

## Required frontend behavior

A frontend must:

1. Lower guest work to semantically correct XIR.
2. Give XEC stable instruction budgets and guest-memory spans.
3. Invalidate or republish prepared work when guest executable semantics change.
4. Preserve XEC status/side-exit results rather than assuming every prepared region completes.
5. Keep raw dynamic XIR throughput separate from source-equivalent or aggregate multi-context metrics.

A frontend must not depend on a particular canonical kernel, macro width, SIMD topology or Metal tier for correctness.

## Internal / experimental throughput surfaces

The following are implementation details or research-facing APIs rather than the emulator contract:

- `XECCanonicalAOTCPUExecutor`
- `XECCanonicalAOTBatchPath`
- `XECCanonicalMacroLanePool`
- `XECCPUX8Topology`
- canonical x8 `Vector4`, `HybridVector3Scalar2`, `HybridVector2Scalar4`
- canonical microbenchmarks and macro-lane benchmark geometry

They may be used by XEC internally or by dedicated performance tests, but a guest frontend should not encode policy around them.

## Adaptive scheduling

`XECAdaptiveScheduler` remains the single scheduling authority. Backend CPU/Metal costs and CPU throughput-shape costs are factual measurements. Policy is recomputed from evidence; a stored benchmark result is never itself a scheduling command.

CPU throughput-shape evidence is currently runtime-scoped. The PR deliberately does not extend the persistent-state wire format with synthetic canonical topology evidence before real emulator workloads establish which dimensions are durable across application versions and devices.

## Fallback contract

Canonical coverage is optional. A canonical miss must not invalidate the prepared program or require the frontend to retranslate it. `XECExecutionEngine` can segment a program into canonical AOT, trace-fast, dispatchless and replicated spans and re-enter faster tiers after uncovered work.

This property is essential for emulator integration: correctness must not depend on catalog coverage.

## First emulator performance gate

The next project should compare, on identical guest blocks and inputs:

```text
reference interpreter
XEC replicated/fallback
XEC prepared execution
comparable JIT/DBT where the platform permits it
```

Report at minimum:

- guest ISA and block identity;
- source guest instruction count;
- generated XIR count;
- canonical / trace-fast / dispatchless / replicated dynamic counts;
- side exits and helper calls;
- p50 / p95 / p99 latency;
- raw dynamic XIR/s;
- guest instructions/s;
- semantic/checksum validation.

Synthetic recurrence throughput is useful as a backend ceiling, but emulator decisions must be based on real guest traces.
