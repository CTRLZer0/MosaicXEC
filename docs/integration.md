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
                   cache / traces / scheduler
                       CPU / accelerators
```

The host adapter may be tightly integrated with its application. Only dependency direction is constrained: MosaicXEC never includes application-private types and never depends on a guest-specific translator.

## CMake package

Installed consumption:

```cmake
find_package(MosaicXEC CONFIG REQUIRED)
target_link_libraries(my_runtime PRIVATE mosaicxec::core)
```

For repository/superproject development, the same public target is available after `add_subdirectory()`:

```cmake
add_subdirectory(path/to/MosaicXEC)
target_link_libraries(my_runtime PRIVATE mosaicxec::core)
```

Apple hosts that use the accelerator backend link `mosaicxec::metal` in addition to `mosaicxec::core`.

Applications should link public MosaicXEC targets rather than reaching into its source tree.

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

For Mosaic this means XEC reuses the existing process-wide `GraphicsBridge::nativeMetalDevice()` rather than creating a parallel Metal ownership domain.

## Translator boundary

MosaicXEC deliberately does **not** ship a generic `dbt` target. Guest decoding and translation products live outside the execution engine.

Within the Mosaic project family:

- `CTRLZer0/MosaicX86-64` owns x86-64 decoding/addressing, its `TranslationEngine`, x86-64 -> AArch64 AOT compilation, translated artifacts/carriers, Darwin x86-64 ABI/runtime and x86-specific tests/tooling.
- MosaicXEC owns guest-agnostic XIR execution, caches, traces, profiling, scheduling, CPU execution and accelerator tiers.
- Mosaic owns product/runtime orchestration, reusable loader/process infrastructure, signing, graphics ownership, runner isolation and mobile-host integration.

The intended rule is:

> MosaicX86-64 generates/translates; MosaicXEC executes/optimizes; Mosaic orchestrates.

MosaicX86-64 may consume MosaicXEC public execution contracts when useful, but MosaicXEC must never depend back on MosaicX86-64.

## What remains host/frontend-owned

A host or frontend should normally keep:

- guest ISA or bytecode decoding;
- ISA-specific lowering/translation policy;
- process and application lifecycle;
- executable/dynamic-code intent policy;
- loader and image ownership;
- graphics presentation ownership;
- application sandbox/policy decisions;
- host-specific logging and UI;
- integration glue that maps invalidation/lifecycle events into MosaicXEC.

## What belongs in MosaicXEC

The reusable engine owns:

- XIR and canonical XIR semantics;
- structural validation, effects, liveness and dataflow;
- generational translation identities and caches;
- trace selection/materialization/planning;
- profiling and adaptive cost modelling;
- CPU scalar/superinstruction execution;
- accelerator admission/scheduling;
- Metal Hot/Dataflow/Stitched implementations;
- in-flight ownership and guest-memory hazard tracking;
- Virtual JIT metadata/gateway contracts;
- backend telemetry and benchmark surfaces.

## Mosaic integration target

The intended Mosaic dependency shape is:

```text
                       Mosaic
       loader / process / signing / graphics / runtime
                 /                         \
                /                           \
       MosaicX86-64                     MosaicXEC
 x86 frontend + AOT/runtime       generic execution backend
                \                           /
                 \------ public contracts-/
```

Mosaic-specific adapters bind host services, lifecycle/invalidation and product policy. XEC implementation files should no longer be duplicated inside Mosaic once the external dependency path is enabled.

## Versioning

Consumers should pin MosaicXEC to a tested version or commit. The C++ ABI is still research-grade; stable package target names do not yet imply a stable binary ABI.
