# Integrating MosaicXEC

MosaicXEC is an external execution engine with deep host integration through explicit provider contracts. The engine must not depend on host-specific loader, process, graphics, UI, lifecycle, or guest-ISA translator implementations.

## Dependency direction

```text
host application / runtime
        |            \
        |             +--> guest frontend / translator
        |                         |
        |                        XIR
        |                         |
        +------------------> MosaicXEC
                              |
                 prepared execution engine
              cache / canonical / traces
                   CPU / accelerators
```

The host adapter may be tightly integrated with its application. Only dependency direction is constrained: MosaicXEC never includes application-private types and never depends on a guest-specific translator.

## CMake package

Installed consumption:

```cmake
find_package(MosaicXEC CONFIG REQUIRED)
target_link_libraries(my_runtime PRIVATE mosaicxec::core)
```

For repository/superproject development:

```cmake
add_subdirectory(path/to/MosaicXEC)
target_link_libraries(my_runtime PRIVATE mosaicxec::core)
```

Apple hosts that use the accelerator backend link `mosaicxec::metal` in addition to `mosaicxec::core`.

## Preferred C++ embedding: prepared programs

Most consumers should use `XECExecutionEngine` rather than manually constructing canonical, wave, SIMD and replicated plans.

```cpp
#include <mosaic/exec/XECExecutionEngine.h>

mosaic::exec::XECExecutionEngine xec;
mosaic::exec::XECPreparedProgram program;
std::string diagnostic;

if (!xec.prepare(xir, program, diagnostic, {
        .boundaryLiveRegisterMask = guestVisibleRegisters,
    })) {
    // translation/preparation failure
}

mosaic::exec::XECMachineState state{};
mosaic::exec::XECPreparedExecutionTelemetry telemetry;
const auto result = xec.execute(
    program, guestMemory, state, instructionBudget, &telemetry);
```

`prepare()` validates and caches the optimized program once, derives canonical AOT admission and the shared dataflow-wave plan, and keeps those details behind an immutable prepared handle.

`execute()` can move between execution tiers inside one logical run:

```text
canonical AOT region
        |
        v
uncovered memory/control gap
        |
        v
canonical AOT region again
```

A canonical miss therefore does not force the rest of a trace onto one slow path. The engine executes only the uncovered segment through dispatchless/replicated fallback and re-checks for a canonical kernel afterwards.

`XECPreparedExecutionTelemetry` reports how many dynamic instructions actually used canonical execution versus fallback. This is the preferred application-level coverage signal.

## Migrating an existing JIT

XEC intentionally provides a migration model similar to a code cache without pretending that an XEC handle is a host function pointer.

```text
traditional JIT                 MosaicXEC
---------------------------     -------------------------------------
emit host machine code          lower guest code to XIR
finalize RW -> RX code          MosaicXECJITPublishXIR(...)
store function pointer          store MosaicXECJITProgramHandle
call native entry               MosaicXECJITExecuteProgram(...)
dirty/invalidate code page      MosaicXECJITMarkDirty(...)
release code allocation         MosaicXECJITReleaseProgram(...)
```

Minimal C flow:

```c
#include <mosaic/exec/XECJITBridge.h>

MosaicXECJITActivate();

MosaicXECJITProgramHandle handle = 0;
MosaicXECPreparedProgramStats stats = {0};

if (!MosaicXECJITPublishXIR(
        xir,
        xir_count,
        guest_visible_register_mask,
        &handle,
        &stats)) {
    /* MosaicXECJITLastError() */
}

MosaicXECMachineState state = {0};
state.status = MOSAIC_XEC_STATUS_RUNNING;
MosaicXECExecutionTelemetry telemetry = {0};

MosaicXECJITExecuteProgram(
    handle,
    guest_memory,
    guest_memory_size,
    &state,
    instruction_budget,
    &telemetry);
```

The C bridge exposes stable numeric XIR opcode/status constants so a C, C++, Rust FFI or emulator core does not need to include C++ execution types.

### Guest code-cache binding and invalidation

An existing JIT usually associates compiled blocks with guest executable pages. XEC can preserve that lifecycle using its Virtual-JIT generation metadata.

```c
MosaicXECJITMutation mutation = {0};
MosaicXECJITRegister(
    guest_code_base,
    guest_code_size,
    MOSAIC_XEC_GUEST_PROT_READ | MOSAIC_XEC_GUEST_PROT_EXEC,
    &mutation);

MosaicXECJITBindProgram(handle, guest_pc);
```

A bound handle captures the containing logical region's base, length and generation. The following operations invalidate overlapping bound prepared programs automatically:

- `MosaicXECJITMarkDirty`;
- a protection mutation that changes the region generation;
- `MosaicXECJITUnregister`.

`MosaicXECJITExecuteProgram` also verifies the captured generation before execution, so a stale bound handle fails closed even if an embedding retains it accidentally.

Programs may remain unbound when the embedding already owns a stronger invalidation domain. Unbound handles are not invalidated by guest-region mutations.

### What changes in a JIT frontend

The reusable migration boundary should be the **lowering stage**, not the guest decoder. Existing projects can keep:

- guest decode;
- block discovery;
- register/flag semantics;
- invalidation policy;
- page ownership;
- guest memory and MMU/TLB layers.

Replace the final host-code emission surface with XIR construction and publish the resulting XIR to XEC. This keeps the ISA-specific frontend independent while allowing XEC to improve its execution tiers without requiring integration changes in every consumer.

XEC never returns an executable host pointer. `MosaicXECJITHostProtection()` maps logical guest execute permission to ordinary readable host data rather than making host memory executable.

## Canonical coverage feedback

`XECCanonicalCoverage` is a control-plane analysis for growing the finite AOT catalog from real workloads.

```cpp
mosaic::exec::XECCanonicalCoverageReport report;
analyzeXECCanonicalCoverage(
    program.canonicalPlan(),
    program.canonicalAOTPlan(),
    report,
    diagnostic);
```

It reports current AOT coverage and repeated canonical motifs that are structurally reusable but not yet represented by a signed kernel. Immediate values remain operand data and do not fragment topology identity.

This report should eventually be weighted with the existing trace/profiler execution evidence. Do not create a parallel hotness profiler only for canonical kernels.

## Process-owned resources

Some platform resources are naturally owned by the embedding process. MosaicXEC accepts these through `XECHostServices`.

```cpp
#include <mosaic/exec/XECHostServices.h>

mosaic::exec::XECHostServices services;
services.userContext = appContext;
services.nativeMetalDevice = [](void* context) noexcept -> void* {
    return static_cast<AppContext*>(context)->nativeMetalDevice();
};
mosaic::exec::setXECHostServices(services);
```

The returned Metal device is borrowed. MosaicXEC does not release it.

For Mosaic this means XEC reuses the existing process-wide graphics Metal device rather than creating a parallel ownership domain.

## Translator boundary

MosaicXEC deliberately does **not** ship a guest decoder. Guest decoding and translation products live outside the execution engine.

Within the Mosaic project family:

- `CTRLZer0/MosaicX86-64` owns x86-64 decoding/addressing, lowering/AOT artifacts and Darwin x86-64 runtime semantics;
- MosaicXEC owns guest-agnostic XIR optimization/execution, caches, canonical kernels, traces, profiling and scheduling;
- Mosaic owns product/runtime orchestration, loader/process infrastructure, signing, graphics ownership, runner isolation and mobile-host integration.

The intended rule is:

> MosaicX86-64 generates/translates; MosaicXEC executes/optimizes; Mosaic orchestrates.

MosaicX86-64 may consume MosaicXEC public execution contracts, but MosaicXEC must never depend back on MosaicX86-64.

## What remains host/frontend-owned

A host or frontend should normally keep:

- guest ISA or bytecode decoding;
- ISA-specific lowering/translation policy;
- process and application lifecycle;
- loader and image ownership;
- graphics presentation ownership;
- application sandbox/policy decisions;
- host-specific logging and UI;
- guest memory/MMU semantics not represented directly by XIR;
- mapping guest invalidation events into XEC when using an unbound handle model.

## What belongs in MosaicXEC

The reusable engine owns:

- XIR and canonical XIR semantics;
- structural validation, effects, liveness and dataflow;
- generational translation identities and caches;
- prepared-program planning and hybrid tier re-entry;
- canonical AOT admission and motif coverage analysis;
- trace selection/materialization/planning;
- profiling and adaptive cost modelling;
- CPU scalar/replicated/dispatchless/SIMD execution;
- accelerator admission/scheduling;
- in-flight ownership and guest-memory hazard tracking;
- Virtual-JIT metadata and JIT-migration contracts;
- backend telemetry and benchmark surfaces.

## Versioning

Consumers should pin MosaicXEC to a tested version or commit. The C++ ABI is still research-grade. The C migration bridge is intentionally simple and fixed-layout, but should also be version-pinned until a formal stable ABI version is declared.
