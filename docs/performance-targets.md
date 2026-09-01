# MosaicXEC CPU performance targets

This branch targets removal of interpreter overhead from the CPU tier without runtime-generated executable memory. Performance claims must always distinguish **raw dynamic XIR/s** from **equivalent XIR/s** after proven semantic elimination or exact result reuse.

## Current physical-device baseline

The current strict benchmark is intentionally hostile to folding: 256 dependent XIR remain 256 optimized fast operations, with `elided = 0` and `folded = 0`.

Device/build:

- Apple M4, `iPad16,3`;
- iPadOS 27.0 build `24A5430a`;
- AppleClang 17.0.0;
- iOS arm64 **Release**;
- LTO enabled;
- 500 warmups / 5,000 measured samples.

Measured p50:

| Tier | p50 | Classification | Throughput |
| --- | ---: | --- | ---: |
| fused dynamic baseline | 458 ns | raw dynamic | **558.95 M XIR/s** |
| static stencil v1 | 333 ns | raw dynamic | **768.77 M XIR/s** |
| replicated-8 | 167 ns | raw dynamic | **1,532.93 M XIR/s** |
| replicated + exact memo miss | 208 ns | raw dynamic | **1,230.77 M XIR/s** |
| exact memo hit, amortized x64 | 16 ns | equivalent | **16,000 M XIR/s** |

`replicated-8` is therefore the CPU throughput baseline that new raw tiers must beat. The old roadmap target of 800M-1B raw XIR/s is obsolete: the current implementation already exceeds 1B at p99 on this strict ALU workload.

The 16B memo result is deliberately **not** raw throughput. The timed hit executes zero fast operations and measures exact guarded result reuse amortized over 64 calls.

## Revised optimization order

1. validate XIR once and keep runtime validation off the hot path;
2. fuse maximal safe pure regions and hoist PC/step bookkeeping;
3. specialize/fold/elide only when semantics prove it safe;
4. cache immutable optimized plans and persistent execution evidence;
5. keep **replicated-8** as the current raw-throughput reference tier;
6. reuse the existing XIR dataflow analysis to build one shared wave/kernel plan;
7. remove per-XIR opcode selection inside homogeneous wave groups;
8. execute independent 64-bit work through a portable SIMD tier, using NEON128 on AArch64;
9. keep homogeneous context pairs in persistent register-major SoA state so NEON does not repeatedly repack AoS state;
10. canonicalize concrete register numbering into stable compact slot topology;
11. build a bounded signed AOT kernel catalog keyed by canonical structure;
12. pin canonical live-ins/temporaries in host locals/registers and write back only declared live-outs;
13. fuse stable multi-block paths into guarded dispatchless trace kernels with side exits;
14. extend the same planner/cost model to mixed ALU, memory and branch workloads;
15. compare against a native-AOT semantic reference and a comparable DBT/JIT where possible.

The CPU fast path never allocates executable memory and never emits, rewrites or patches host machine code at runtime.

## Active work in this PR

The new direction is now represented by concrete execution/control-plane components on `perf/xec-billion-xir`:

- `XECVectorBackend`: portable vector capability without exposing host vector types in the ABI;
- `XECWaveKernelPlan`: shared dataflow-derived control-plane plan;
- `XECDispatchlessCPUExecutor`: one opcode selection per homogeneous dataflow group;
- `XECSIMDCPUExecutor::execute`: intra-context 64x2 SIMD for independent same-op operations;
- `XECSIMDCPUExecutor::executePair`: inter-context NEON x2 for homogeneous ordinary machine states;
- `XECVectorMachineState2`: persistent architecture-neutral SoA state for two homogeneous contexts;
- `XECSIMDCPUExecutor::executePackedPair`: NEON execution directly over persistent SoA state;
- `XECCanonicalKernelPlan`: deterministic alpha-renaming and structural kernel identity;
- `mosaicxec-vector-bench`: serial/inter-context and parallel/intra-context measurements;
- `mosaicxec-packed-pair-bench`: scalar x2 vs convenience NEON x2 vs persistent SoA NEON x2;
- vector, packed-state and canonical-identity contract tests.

These remain experimental tiers. `replicated-8` remains the performance fallback until physical-device measurements prove a new path wins.

### Shared wave kernel plan

`XECWaveKernelPlan` is the common control-plane representation for dispatchless and SIMD execution. It reconstructs the optimized fast-operation view and delegates dependency proof to the existing `buildRegisterDataflowPlan()` implementation.

```text
optimized pure XIR
      |
      v
existing XIRDataflowPlan
      |
      v
wave kernel plan
      |
      +---- homogeneous opcode groups ----> dispatchless scalar
      |
      +---- independent same-op pairs ----> SIMD/NEON
```

There is deliberately no second liveness or dependency engine.

### Dispatchless wave execution

The first dispatchless tier moves opcode selection from every XIR to every homogeneous dataflow group. Within a covered group the host loop is opcode-specialized AOT code, so the executor no longer reloads and switches on the opcode for every operation.

Admission is conservative: if a region would still require approximately one group per operation, it falls back to the proven `replicated-8` path rather than paying extra plan indirection for no reduction in dispatches.

This phase does **not** yet claim complete dispatch elimination for arbitrary serial mixed-op traces. It is the reusable foundation for larger canonical kernels.

### Intra-context SIMD / NEON

Independent same-op instructions in one dataflow wave can be packed into 128-bit vectors. For the current 64-bit XIR register model, NEON provides two 64-bit lanes.

Supported first-pass semantics:

- `MoveImmediate`;
- `Move`;
- `Add` / `Subtract`;
- `BitAnd` / `BitOr` / `BitXor`;
- per-lane `ShiftLeft` / `ShiftRight` with XIR's `& 63` shift semantics.

The implementation uses public compiler intrinsics from `<arm_neon.h>` and ordinary signed AArch64 code. No JIT entitlement or executable-memory transition is involved.

A serial dependency chain has width one and therefore should **not** be presented as an intra-context SIMD opportunity.

### Inter-context NEON x2

For serial guest code, two homogeneous execution contexts can occupy the two 64-bit NEON lanes:

```text
context A r0 ----\
                  > uint64x2_t r0
context B r0 ----/

same XIR semantic operation
          |
          v
one NEON operation
          |
          +---- lane 0 -> context A
          +---- lane 1 -> context B
```

This preserves every dynamic XIR operation for both contexts; aggregate throughput must therefore be reported as the sum of both real contexts, never as a fabricated single-context speedup.

### Persistent packed SoA state

`XECVectorMachineState2` removes avoidable pair construction from the repeated hot path. Its public representation is architecture-neutral:

```text
registers[0] = { contextA.r0, contextB.r0 }
registers[1] = { contextA.r1, contextB.r1 }
...
registers[31] = { contextA.r31, contextB.r31 }
```

Each register pair is 16-byte aligned. On NEON hosts `executePackedPair()` can load one pair with `vld1q_u64`, keep vector register state through the region, and write only declared live-outs with `vst1q_u64`.

Control state remains per lane. The fast path requires compatible lockstep PCs/status; divergence or unsupported execution falls back to the mature replicated path without discarding either lane's state.

The scheduler should therefore pack once when it forms a stable homogeneous pair and keep the pair in SoA form across multiple regions/traces. Pack/unpack helpers are control-plane boundaries, not instructions that should be paid for every XIR region.

## Canonical dispatchless kernel roadmap

Wave grouping removes dispatch only where dataflow exposes homogeneous work. The larger goal remains **zero per-XIR opcode dispatch inside covered serial regions/traces**.

### Canonical register topology — implemented foundation

`XECCanonicalKernelPlan` alpha-renames concrete XIR registers into compact slots according to semantic first use (sources before destination). Concrete register numbers therefore do not fragment the kernel identity.

```text
ADD r17, r4,  r29
XOR r9,  r17, r4
SUB r4,  r9,  r29
AND r20, r4,  r17
```

and an equivalent region using unrelated register numbers normalize to the same structure:

```text
s2 = ADD s0, s1
s3 = XOR s2, s0
s0 = SUB s3, s1
s4 = AND s0, s2
```

The canonical plan stores:

- canonical fast operations whose register fields address local slots;
- slot-to-concrete-register mapping;
- canonical live-in/live-out/written masks;
- a stable structural hash over opcode/slot topology and boundary contract.

`MoveImmediate` values are deliberately **not** part of the structural hash. They remain operand data, allowing one signed AOT kernel to serve identical topology with different constants.

Contract tests require unrelated concrete register numbering to produce the same structural identity and require different immediate values to reuse the same identity while retaining distinct operand data.

### Next: bounded signed AOT kernel catalog

A canonical structural hash becomes the lookup identity for a finite catalog of precompiled/signed kernels. A kernel loads declared live-ins once, keeps temporaries in host locals/registers, executes the static scalar/NEON sequence, and stores only declared live-outs.

The success criterion is no longer merely "reach 1B raw XIR/s". `replicated-8` already measures 1.53B raw on the strict chain. Canonical kernels must instead do at least one of the following:

- beat **1.53B raw XIR/s** on the same strict Release workload;
- materially reduce host work/register traffic at similar throughput;
- win on mixed emulator traces where replicated per-XIR dispatch and virtual-register indexing become more expensive;
- improve p95/p99 latency without sacrificing correctness.

The catalog must remain bounded. Structural frequency evidence from real emulator/application traces should determine which kernels deserve signed code-space. A catalog miss always falls back to existing execution tiers. Runtime state contains kernel IDs and operand/live-set data only; it never contains generated executable code.

### Register pinning

The intended kernel shape is:

```text
architectural state
      |
      | load canonical live-ins once
      v
host locals / registers
      |
      | static AOT scalar / NEON sequence
      v
write declared live-outs once
```

Calling a local-slot array "register pinning" is not sufficient. The milestone is complete only when generated host code/device measurements demonstrate that AppleClang can keep the useful canonical live set in host registers across the kernel.

## Benchmark matrix

### `strict-dynamic-chain`

A 256-XIR serial dependency chain. Use it to measure:

- replicated-8 single-context raw throughput;
- two independent replicated contexts as the scalar aggregate baseline;
- convenience inter-context NEON x2 aggregate raw throughput;
- persistent SoA NEON x2 aggregate raw throughput;
- future canonical serial dispatchless kernels.

`mosaicxec-packed-pair-bench` reports **512 real dynamic XIR per timed call** for the x2 tiers (256 per context). This is aggregate throughput, not single-context latency acceleration.

### `parallel-dataflow`

256 dynamic XIR arranged as wide dependency waves. Use `mosaicxec-vector-bench` to measure:

- replicated-8;
- dispatchless wave groups;
- intra-context SIMD/NEON;
- SIMD gather/scatter overhead;
- dispatch-group count and SIMD coverage.

### `mixed-emulator-trace` — required next

Add a representative trace containing:

- integer ALU;
- address calculation;
- load/store fast paths;
- compare/conditional control flow;
- indirect exit/trace boundary;
- realistic live-set pressure.

This workload is the main indicator of distance from a DBT/JIT. Pure ALU billion-XIR results alone are not sufficient to claim emulator-level parity.

### `native-aot-reference` — required next

Implement the same strict and mixed semantics directly in C++ so AppleClang can produce ordinary optimized AArch64 without XIR dispatch. Compare XEC against this ceiling using identical inputs, output checksums and percentile reporting.

## Metrics that must remain separate

Every device report should include:

- source XIR count;
- optimized fast-operation count;
- folded/elided counts;
- p50 / p95 / p99;
- raw dynamic XIR/s;
- equivalent XIR/s only when work was proven unnecessary;
- SIMD backend and lane count;
- number of SIMD-covered operations;
- context count for inter-context SIMD;
- dispatch/group/kernel count for dispatchless tiers;
- packed vs ordinary context-state mode;
- checksum/correctness status;
- build configuration and full XEC commit SHA.

Never divide source XIR by elapsed time and label the result raw throughput when those XIR were folded, elided or memoized.

## Cache/admission policy

Exact result caching remains valuable but must be adaptive. On the Release strict benchmark the replicated memo-miss path is slower than plain replicated execution, so regions with low input locality should bypass result-cache probes entirely.

The scheduler should learn independently whether a region benefits from:

- replicated scalar execution;
- dispatchless wave execution;
- intra-context SIMD;
- inter-context SIMD batching;
- persistent packed inter-context SIMD;
- canonical AOT kernel execution;
- guarded result reuse;
- Metal/other accelerator execution.

Backend policy is runtime evidence. Canonical work and stable evidence may persist; live executable state and runtime policy do not.

## Research lineage

XEC adapts established interpreter/VM ideas under the stricter constraint that every host instruction is compiled and signed before launch:

- Stefan Brunthaler, **Efficient Interpretation using Quickening**;
- Brunthaler, **Inline Caching Meets Quickening**;
- Brunthaler, **Speculative Staging for Interpreter Optimization**;
- Xu/Kjolstad, **Copy-and-Patch Compilation** — inspiration for prebuilt stencils only, not runtime executable patching;
- Xu/Kjolstad, **Deegen** — generated VM structure, specialization, register pinning and slow-path separation;
- Fallin/Bernstein, partial evaluation of interpreter semantics;
- Ertl/Gregg, dispatch replication and branch-prediction behavior.

The XEC adaptations remain data-driven:

```text
research technique            XEC form
--------------------------    -----------------------------------------------
quickening                    immutable specialized execution plans
inline caching                guarded data/result caches
instruction replication       replicated-8 static dispatch sites
stencils                      finite signed AOT handler/kernel catalog
register pinning              canonical live-in/temp/live-out kernel slots
partial evaluation            optimizer + canonical AOT specialization
SIMD                          dataflow-proven packing / homogeneous contexts
trace compilation             guarded precompiled trace-kernel selection
runtime code generation       deliberately absent
```

## What "better than JIT" must mean

XEC should not claim universal superiority over optimizing JIT-generated native code. The product-level goal is a better execution system on platforms where runtime executable memory is restricted or undesirable:

- no JIT entitlement/helper application;
- no `MAP_JIT`, RWX or RW->RX path;
- no firmware-specific runtime code-generation dependency;
- persistent translation/plan warm starts;
- adaptive semantic work elimination and result reuse;
- scalar, SIMD and accelerator tiers selected by evidence;
- predictable installation and launch UX.

The technical parity milestone is a mixed emulator trace within a small measured gap of the native-AOT/JIT reference, not an isolated synthetic XIR headline.
