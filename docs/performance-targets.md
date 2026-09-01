# MosaicXEC CPU performance targets

This branch targets the removal of interpreter overhead from the CPU tier. The long-term stretch goal is **1,000 M+ equivalent XIR instructions/s** on suitable workloads, but no throughput claim is accepted until measured on physical hardware.

Two metrics must remain separate:

- **raw dynamic XIR/s**: XIR operations that still execute dynamically;
- **equivalent XIR/s**: original XIR semantics retired after proven folding, dead-work elimination, constant-region collapse or an exact guarded result-cache hit.

A billion equivalent XIR/s is meaningful only when the report also says which transformations removed work. It must never be presented as one billion generic dynamic interpreter dispatches per second.

## Optimization order

1. validate once at compile time;
2. hoist runtime-invariant checks out of execution;
3. fuse maximal safe straight-line regions;
4. update PC/step bookkeeping once per fused region;
5. predecode compact operations and eliminate repeated opcode/register validation;
6. apply constant/copy folding and liveness-driven dead-work elimination;
7. cache immutable optimized execution plans so repeated XIR does not repeat validation, region discovery, liveness or specialization;
8. memoize eligible pure regions with exact live-in comparison and bounded live-out patches;
9. canonicalize hot region register topology and select **dispatchless AOT kernels**;
10. pin region live-ins/temporaries in host locals/registers and write back only declared live-outs;
11. vectorize independent dataflow with a portable SIMD tier (NEON on AArch64/Apple Silicon);
12. fuse stable block sequences into guarded dispatchless trace kernels with side exits;
13. preserve scalar fallbacks for partial budgets, arbitrary entry PCs, memory traps and control-flow edges;
14. benchmark baseline dynamic execution, dispatchless execution, SIMD, semantic elimination, memo hits/misses and native references separately.

The CPU fast path never allocates executable memory and never emits or patches host machine code at runtime.

## Measured strict-dynamic baseline

The first strict tier-by-tier device benchmark on an Apple M4 (`iPad16,3`) used a 256-XIR dependency chain specifically constructed to remain dynamic. The measured plan contained all 256 fast operations with **zero elided and zero folded instructions**.

Build used for this baseline: AppleClang 17.0.0, iOS arm64 **Debug**, 500 warmups and 5,000 measured samples.

```text
strict-dynamic-chain
source XIR:             256
optimized fast ops:     256
elided:                    0
folded:                    0
fused regions:             1

baseline p50:          500 ns
raw dynamic:           512 M XIR/s
```

Experimental alternatives in the same run did not beat the fused baseline median:

```text
dynamic baseline       512 M raw XIR/s
replicated-8           439 M raw XIR/s
static stencil v1      323 M raw XIR/s
```

`replicated-8` nevertheless produced a substantially tighter p99 in that run, so it remains interesting as a low-jitter execution policy rather than the default throughput path. The first three-wide static stencil catalog should likewise remain experimental: dispatching 86 stencil chunks for a 256-XIR region does not remove enough control overhead to justify itself on this workload.

The same benchmark measured an exact region memo hit at 125 ns p50, or **2,048 M equivalent XIR/s**, but this number is intentionally classified as equivalent throughput because no dynamic fast operations execute on a hit.

These measurements establish the next CPU goal: improve the **512 M raw dynamic XIR/s** path without relying on semantic elimination or repeated-input memoization.

## Dispatchless execution roadmap

Per-XIR opcode dispatch is not an architectural requirement. It exists only while the executor must decide at runtime which semantic operation every `XECFastOperation` represents. The next major CPU milestone is to move that decision to execution-plan construction and pay at most one runtime selection per region or hot trace.

### Do not optimize only the switch

Removing only the opcode `switch` is expected to provide a limited gain because the current fused executor still spends time on operation fetches, operand-index decoding, indirect virtual-register accesses and loop bookkeeping. Based on the current M4 baseline, **1.15x-1.4x** is a useful experimental range for isolated dispatch removal, not a performance promise:

```text
current raw baseline       512 M XIR/s
1.15x experimental point  ~589 M XIR/s
1.40x experimental point  ~717 M XIR/s
```

A successful dispatchless design should therefore remove the larger interpretation envelope, not merely replace a branch.

### Canonical dispatchless kernels

Hot pure regions should be converted to a canonical register topology. Guest/XIR register numbers are alpha-renamed into compact local slots so structurally identical regions can share the same precompiled kernel even when their concrete register numbers differ.

```text
concrete region
    |
    v
liveness + dataflow
    |
    v
canonical slot assignment
    |
    v
structural kernel key
    |
    +---- catalog hit ----> precompiled dispatchless kernel
    |
    +---- catalog miss ---> current fused executor
```

Example:

```text
ADD r17, r4,  r29
XOR r9,  r17, r4
SUB r4,  r9,  r29
AND r20, r4,  r17
```

can be canonicalized to:

```text
s2 = ADD s0, s1
s3 = XOR s2, s0
s0 = SUB s3, s1
s4 = AND s0, s2
```

The matching AOT kernel already exists in the signed application binary. Runtime data contains only the selected stable kernel ID and the live-in/live-out slot mapping. No host executable memory is generated, rewritten or patched.

### Register pinning is part of the milestone

The intended kernel shape is not another mini interpreter:

```text
load declared live-ins once
    |
    v
host locals/registers
    |
    v
static ALU / SIMD sequence
    |
    v
store declared live-outs once
```

This removes, where the kernel covers the region:

- per-XIR opcode dispatch;
- repeated `XECFastOperation` opcode/operand decoding;
- repeated `state.registers[index]` source/destination lookup;
- most per-operation loop bookkeeping;
- unnecessary architectural register write-back for XIR temporaries.

The compiler is then free to perform ordinary AOT instruction scheduling and host register allocation across the complete kernel.

### Performance hypothesis

The roadmap treats the following as **benchmark hypotheses**, never as claims:

| Step | Experimental target relative to current 512 M raw baseline |
| --- | ---: |
| isolated opcode-dispatch removal | ~1.15x-1.4x |
| canonical dispatchless region kernel | ~1.4x-2.0x |
| dispatchless + effective register pinning | ~1.5x-2.5x where the live set fits well |
| SIMD/NEON on independent dataflow | workload-dependent; measure separately |

A particularly useful milestone is **~800 M-1,000 M raw dynamic XIR/s without SIMD** on an ALU-heavy strict-dynamic workload. Reaching it would show that interpretation overhead has been substantially removed before vectorization is added.

These multipliers overlap and **must not be multiplied together as forecasts**. Every tier must be compared against the same strict workload and report source XIR, actual runtime operations, p50/p95/p99 latency and correctness checksum.

### From regions to dispatchless traces

The existing trace profiler/planner can later extend the same mechanism across multiple hot blocks. A stable path can select one guarded AOT trace kernel and side-exit to the generic executor if its assumptions fail:

```text
one trace selection
      |
      v
[ block A | block B | block C ]
      |
      +---- expected path ----> dispatchless execution
      |
      +---- guard failure ----> side exit / generic XEC
```

The end state is therefore not literally zero runtime control decisions for arbitrary guest code. It is **zero per-XIR dispatch inside covered regions/traces**, with one bounded selection at the execution-unit boundary.

### SIMD follows a cleaner scalar core

SIMD should be layered on top of dispatchless/dataflow-aware kernels rather than used to hide interpreter overhead. The portable vector tier should map to NEON on stock iOS/iPadOS AArch64 and may later map to other host vector ISAs.

```text
canonical XIR
    |
    v
liveness / folding / dataflow
    |
    v
dispatchless kernel selection
    |
    +---- scalar dependency chain
    |
    +---- SIMD-packable wave ---> NEON / host vector backend
```

This ordering gives SIMD a clean baseline and makes its contribution measurable independently of dispatch removal.

## Cache hierarchy

```text
guest/frontend
    |
    v
persistent XIR translation image
    |
    v
validated XIR
    |
    v
optimized execution plan cache
    |  fusion + liveness + folding + live-set contract
    v
per-context guarded result cache
    |  exact live-in -> live-out for pure regions
    v
AOT stencil / baseline CPU / accelerator tier
```

`XECExecutionPlanCache` treats hashes only as bucket selectors and verifies canonical XIR exactly before returning a plan. `XECRegionResultCache` is deliberately per execution context and direct-mapped: the hot path contains no mutex, and a cached result is applied only after exact live-in register comparison.

With a 256-XIR region, 1,000 M equivalent XIR/s corresponds to a full-region memo-hit latency below 256 ns. That is a concrete device benchmark target, not an assumption.

## Research lineage we can adapt without JIT

XEC should reuse proven ideas but reinterpret them under the stricter rule that every host instruction is already compiled and signed before launch.

- Stefan Brunthaler, **Efficient Interpretation using Quickening** (DLS 2010): instruction specialization/quickening without requiring a JIT. DOI: https://doi.org/10.1145/1869631.1869633
- Stefan Brunthaler, **Inline Caching Meets Quickening** (ECOOP 2010): inline-cache style specialization without dynamic translation. https://link.springer.com/chapter/10.1007/978-3-642-14107-2_20
- Stefan Brunthaler, **Speculative Staging for Interpreter Optimization** (2013): optimized interpreter derivatives are compiled together with the interpreter and selected at runtime; this is particularly close to XEC's intended AOT-stencil model. https://arxiv.org/abs/1310.2300
- Stefan Brunthaler, **Multi-Level Quickening: Ten Years Later**: static superinstructions and deeper purely interpretative specialization motivate multi-stage XEC quickening.
- Haoran Xu and Fredrik Kjolstad, **Copy-and-Patch Compilation**: a library of implementation stencils demonstrates the value of prebuilt execution fragments. XEC must not copy the runtime binary patching step; it can instead select from a finite signed stencil catalog and patch only ordinary operand data. https://arxiv.org/abs/2011.13127
- Haoran Xu and Fredrik Kjolstad, **Deegen**: bytecode specialization/quickening, register pinning, slow-path outlining and generated VM structure provide useful design targets for an AOT-only execution engine. https://arxiv.org/abs/2411.11469
- Chris Fallin and Maxwell Bernstein, **Partial Evaluation, Whole-Program Compilation**: specializing interpreter semantics with respect to the program demonstrates that substantial interpreter overhead can be removed mechanically from a single semantic source of truth. https://arxiv.org/abs/2411.10559

The XEC adaptation is intentionally different from a JIT:

```text
research idea                 XEC adaptation
--------------------------    ---------------------------------------------
quickening                    select precompiled derivative/stencil IDs
inline caching                guarded data caches, no code rewriting
copy-and-patch stencils       finite signed handler catalog + operand data
register pinning              small live-in/live-out region contracts
partial evaluation            XIR -> immutable specialized execution plans
superinstructions             fused 4/8/16+ XIR static execution regions
runtime recompilation         persistent plan/evidence reuse across launches
```

## Unified-memory direction

Unified memory is an optimization capability, not an Apple-specific assumption. On hardware exposing true CPU/GPU unified memory, XEC should keep canonical state, execution metadata and accelerator-visible data resident in one allocation domain and transfer **ownership/synchronization**, not payload copies, between tiers. On discrete-memory systems the same APIs must degrade to explicit transfer-aware scheduling.

The scheduler must therefore distinguish ordinary Metal shared-storage support from actual unified-memory hardware and include migration/synchronization cost in backend decisions.

## What “better than JIT” must mean

XEC should not claim universal superiority over optimizing JIT-generated native code. The stronger target is a better **end-to-end execution system** for environments where runtime executable memory is restricted or undesirable:

- no JIT entitlement or helper application;
- no firmware-specific runtime code-generation dependency;
- persistent XIR and optimized-plan warm starts;
- persistent adaptive evidence and trace topology;
- semantic work elimination and guarded result reuse;
- CPU/accelerator selection on unified-memory hardware;
- predictable installation and launch UX.

If XEC can approach native/JIT steady-state performance on important emulator workloads while also removing JIT setup, warm-up and platform friction, that is the product-level win this branch is designed to test.
