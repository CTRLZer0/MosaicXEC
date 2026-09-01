# Persistent adaptive execution

MosaicXEC is designed to approximate the useful adaptive properties of a JIT without requiring runtime-generated executable CPU memory. Persistent adaptive execution extends that model across process and emulator lifetimes: XEC can start from previously measured evidence instead of relearning every workload from a cold state.

The feature is deliberately **guest-ISA neutral** and **storage neutral**.

## Ownership boundary

```text
frontend / DBT / emulator
        |
        | lowers work + supplies stable identity domain
        v
       XIR
        |
        v
   MosaicXEC
   - runtime workload keys
   - profiling / traces
   - backend cost model
   - persistent evidence blob
        |
        | opaque bytes
        v
embedding host
   - filesystem / database
   - atomic publication
   - cache lifetime
   - signing / product policy
```

MosaicXEC never opens a cache file. `XECPersistentState::serialize()` emits a versioned bounded blob and `deserialize()` validates it fail-closed. The embedding host decides where and when that blob is stored.

For the Mosaic ecosystem specifically:

- **Mosaic** owns application lifecycle, host resources and generic AOT cache/publication.
- **MosaicX86-64** owns x86-64 decoding, translation and AOT artifacts/runtime.
- **MosaicXEC** owns guest-neutral execution, adaptive scheduling, traces and learned execution evidence.

MosaicXEC must not depend on MosaicX86-64. An x86 frontend can consume XEC, but XEC cannot acquire x86-specific concepts.

## Runtime identity versus persistent identity

`XECBlockKey` remains the fast process-local identity:

```text
{ guestAddress, mappingGeneration }
```

It is correct for invalidation and runtime lookup but intentionally unsuitable for persistence because ASLR, remapping and new emulator address spaces can change both fields.

`XECPersistentWorkloadIdentity` therefore separates stable semantic/source identity from the runtime mapping:

```text
{
    workloadKind,
    XIR content hash,
    stable source identity hash,
    frontend domain hash,
    semantic version
}
```

### Why content hash alone is not enough

Two unrelated guest blocks can lower to exactly the same XIR. Small returns, stubs, constant materialization blocks and duplicated compiler output are common examples. Treating those blocks as the same persistent workload would mix their hotness, outgoing edges and backend measurements.

`sourceIdentityHash` prevents that aliasing while remaining independent from ASLR. It is caller-owned because only the frontend knows what constitutes a stable guest source location.

Recommended examples:

```text
MosaicX86-64 / DBT:
    sourceIdentityHash = hash(module content identity, guest RVA)

ROM/image emulator:
    sourceIdentityHash = hash(image identity, stable guest block key)

content-addressed synthetic workload:
    sourceIdentityHash = 0
```

A raw runtime virtual address should not be used as the stable source identity when that address can move between executions.

The frontend domain hash is also caller-owned. Examples include a translation profile, guest ABI domain, bridge ABI revision or emulator-core semantic domain. The semantic version is an explicit invalidation epoch for changes where the same source identity and XIR no longer imply equivalent guest-visible behavior.

This separation allows the following two runtime blocks to recover the same learned evidence:

```text
run N:     guest 0x0000000100200000 generation 3
run N+1:   guest 0x00000007f0010000 generation 19

module identity + RVA unchanged
XIR content unchanged
semantic domain unchanged

                 same persistent identity
```

while two distinct blocks that happen to lower to identical XIR remain separate through different `sourceIdentityHash` values.

## Persist evidence, never policy

XEC persists factual observations:

- execution count and executed-instruction history;
- CPU/accelerator execution counts;
- maximum observed ready-context width;
- backend timing estimates by context bucket;
- submission, queue and GPU timing components;
- backend compilation/materialization cost;
- stable block-to-block trace topology.

It does **not** persist a final scheduler decision such as `use MetalHot`.

On restore, `XECAdaptiveScheduler` receives the evidence and runs the current cost model again. A new XEC version, new residency state or newly available backend can therefore make a different decision immediately.

## Bounded historical confidence

Historical data should remove unnecessary warm-up, not make the scheduler immutable. Restore therefore caps the effective number of historical cost samples. The measured estimate is retained while its confidence is bounded, allowing new samples to move the EWMA quickly.

Historical execution counts are also bounded before being merged into the live profiler. Related counters are scaled proportionally when the execution count is capped so restored evidence remains internally consistent.

A workload can therefore remain recognizably hot without millions of old executions dominating current behavior.

## Execution environments

Behavioral evidence and performance evidence have different portability.

A block that was hot yesterday is usually still a useful hotness hint after moving to another device. A Metal timing measured on one GPU/OS/runtime combination is not necessarily valid on another.

Each persistent record therefore carries an embedding-provided `executionEnvironmentHash`.

Default restore behavior is:

```text
same environment:
    restore hotness + backend costs

different environment:
    restore hotness
    discard backend costs
```

An embedding may explicitly allow cross-environment costs, but this is not the default.

The environment hash should describe performance-relevant state such as host architecture/device family and backend implementation epoch. It should not contain process-local addresses.

## Persistent trace topology

`XECTraceProfiler` records transitions with runtime `XECBlockKey` values. `XECPersistentState` converts those edges into stable-identity-to-stable-identity transitions through `XECPersistentBlockBinding`.

Example:

```text
run N

0x2000/g1  ----4x---->  0x2010/g1
   |                       |
 stable A                stable B

run N+1

0x710000/g7 ----restore--> 0x930000/g11
   |                         |
 stable A                  stable B
```

The restored edge is inserted into the ordinary trace profiler. Existing trace selection and materialization therefore benefit without a second trace planner or a persistence-specific execution path.

Transition snapshots are cumulative. The intended lifecycle restores persistent edges into the live profiler before execution, lets new executions increase those counters, then captures the resulting cumulative snapshot at a checkpoint. Repeated checkpoints in the same session therefore do not double-count historical edges.

This is especially important for emulator and DBT workloads because guest mappings can be recreated often while control-flow behavior remains highly repetitive.

## Suggested emulator / DBT lifecycle

```text
1. frontend decodes/translates guest work to canonical XIR
2. derive stable source identity from image/module identity + guest-stable offset/key
3. derive frontend domain + semantic version
4. register the current runtime workload with XEC
5. restore matching scheduler evidence
6. bind current blocks and restore trace edges
7. execute normally; current measurements refine restored evidence
8. at a safe checkpoint, capture scheduler evidence and trace topology
9. serialize the knowledge blob
10. host atomically publishes it using its own cache policy
```

A DBT frontend is not required to generate host executable code at runtime. It can use the same lifecycle with pretranslated/AOT artifacts and let XEC provide adaptive scheduling and execution knowledge.

## Mosaic and MosaicX86-64 integration

For MosaicX86-64, the translated artifact remains owned by the x86 AOT pipeline. XEC persistence should reference canonical XIR/workload semantics exposed to XEC, not duplicate `TranslatedBlock`, Mach-O carrier or signing data.

A suitable MosaicX86-64 identity can conceptually be derived as:

```text
sourceIdentityHash = hash(translated module content identity, guest RVA)
domainHash         = hash(translation profile, guest ABI, bridge ABI epoch)
semanticVersion    = XEC-facing translator semantics epoch
contentHash        = XEC-owned canonical XIR hash
```

The exact hash composition remains a MosaicX86-64 concern. XEC only consumes the resulting opaque values.

For Mosaic, the natural integration point is the existing architecture-neutral AOT preparation/cache lifecycle. Mosaic can publish an XEC knowledge blob adjacent to the prepared application artifacts and invalidate it when the frontend domain, semantic version or source identity inputs change.

The important dependency direction remains:

```text
MosaicX86-64 -----> MosaicXEC
       \              /
        \            /
             Mosaic
          host/orchestration
```

There is no dependency from MosaicXEC back to either project.

## Why this can outperform traditional JIT warm-up

A conventional per-process JIT normally repeats at least part of this sequence after every launch:

```text
cold execution -> profile -> threshold -> optimize -> steady state
```

Persistent XEC can instead do:

```text
validate identity -> restore evidence -> optimized scheduling from first use
```

The benefit is not that every XEC backend is inherently faster than generated native code. The architectural advantage is that XEC can retain behavioral knowledge across lifetimes while remaining compatible with environments where runtime CPU code generation is unavailable or undesirable.

Performance claims must still be demonstrated per workload and device.

## Non-goals

Persistent adaptive execution does not:

- create RWX or RW-to-RX CPU mappings;
- serialize live registers, stacks, pointers or in-flight GPU resources;
- snapshot Metal objects or command buffers;
- replace the embedding host's filesystem/cache layer;
- embed guest-ISA-specific decoder or ABI policy in MosaicXEC;
- make a persisted backend choice authoritative.

Only stable learned evidence crosses the process boundary.
