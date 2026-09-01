# Integrating MosaicXEC

MosaicXEC is designed as an external execution engine with deep host integration through explicit provider contracts. The engine must not depend on host-specific loader, process, graphics, UI, or lifecycle subsystems.

## Dependency direction

```text
host application
  loader / VM / emulator / DBT / graphics / lifecycle
                       |
                 host adapter
                       |
             MosaicXEC public API
                       |
  XIR / cache / traces / scheduler / CPU / accelerators
```

The host adapter is intentionally allowed to be tightly integrated with its application. Only the dependency direction is constrained: MosaicXEC never includes or calls application-private types directly.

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

This is important for applications that already centralize graphics ownership. For example, Mosaic can inject its existing process-wide `GraphicsBridge::nativeMetalDevice()` so graphics translation and XEC use the same native device instead of creating parallel Metal ownership domains.

## What remains host-owned

A host should normally keep:

- guest ISA/bytecode decoding and frontend-specific lowering;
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
- backend telemetry and benchmark surfaces.

## Mosaic integration target

Mosaic should eventually consume MosaicXEC as an external CMake dependency while retaining Mosaic-specific adapters around its existing boundaries:

```text
DynamicExecutionIntent / Virtual JIT gateway / DBT frontend
                         |
                 Mosaic XEC adapter
                         |
                      XIR API
                         |
                     MosaicXEC
                         |
        host services -> GraphicsBridge device
```

This preserves the current close integration without making the engine Mosaic-specific.

## Versioning

Consumers should pin MosaicXEC to a tested version or commit. The C++ ABI is still research-grade; stable package targets do not yet imply a stable binary ABI.
