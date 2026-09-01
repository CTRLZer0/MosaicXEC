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
9. quicken hot regions toward a finite catalog of precompiled/signed AOT execution stencils;
10. preserve scalar fallbacks for partial budgets, arbitrary entry PCs, memory traps and control-flow edges;
11. benchmark baseline dynamic execution, semantic elimination, memo hits/misses and native references separately.

The CPU fast path never allocates executable memory and never emits or patches host machine code at runtime.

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
