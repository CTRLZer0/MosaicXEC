<div align="center">

<img src="https://github.com/CTRLZer0/Mosaic/raw/main/assets/logo-nobg.png" width="440" alt="Mosaic" />

# MosaicXEC

### Heterogeneous execution and optimization backend for the Mosaic ecosystem.

![IR: XIR](https://img.shields.io/badge/IR-XIR-8a63d2?style=flat-square)
![CPU: C++20](https://img.shields.io/badge/CPU-C%2B%2B20-2f6feb?style=flat-square)
![Accelerator: Metal](https://img.shields.io/badge/Accelerator-Metal-0ea5e9?style=flat-square)
![Status: experimental](https://img.shields.io/badge/Status-experimental-f59e0b?style=flat-square)
![Licensing: AGPL / Commercial](https://img.shields.io/badge/Licensing-AGPL%20%2F%20Commercial-3da639?style=flat-square)

[Overview](#overview) · [Architecture](#architecture) · [Capabilities](#capabilities) · [Build](#build) · [Embedding](#embedding)

</div>

---

## Overview

**MosaicXEC — eXecution Compilation** is a standalone heterogeneous execution backend extracted from [Mosaic](https://github.com/CTRLZer0/Mosaic).

External frontends lower work into validated **XIR**. MosaicXEC then owns the reusable machinery for CPU execution, translation caching, traces, profiling, adaptive scheduling, persistent execution knowledge, hot-block admission, in-flight ownership, guest-memory hazards and optional Apple Metal execution tiers.

> **Frontends describe work. XEC decides how to execute it. The host owns product lifecycle and platform resources.**

MosaicXEC is deliberately guest-ISA neutral. It does not contain an x86 decoder, Android runtime or product-specific loader. Those layers remain separate so the execution engine can be reused by translators, emulators, virtual CPUs and compatibility runtimes without reverse dependencies.

Persistent adaptive execution allows XEC to retain factual hotness, timing and trace evidence across process lifetimes while keeping runtime mappings, live machine state and product cache ownership outside the engine. XEC persists evidence rather than backend policy, so every new run still uses the current scheduler and cost model.

> [!IMPORTANT]
> MosaicXEC is experimental infrastructure. Its CPU and Metal execution surfaces are research-grade and must be benchmarked and validated for each workload rather than assumed to outperform a native/JIT baseline.

## Architecture

```text
frontend / translator / emulator / virtual CPU
                    │
                    ▼
                   XIR
                    │
                    ▼
       validation · effects · liveness
        dataflow · memory footprints
                    │
                    ▼
        cache · traces · profiler
      persistent evidence · scheduler
               cost model
             /             \
            /               \
       CPU XEC          Metal XEC
   scalar / superops   Hot / Dataflow /
                       Stitched tiers
            \               /
             \             /
           shared execution state
                    │
                    ▼
              host services
```

### Ecosystem boundary

| Project | Responsibility |
|---|---|
| [Mosaic](https://github.com/CTRLZer0/Mosaic) | Product/runtime orchestration, loader/process, signing, graphics/device ownership and platform integration |
| [MosaicX86-64](https://github.com/CTRLZer0/MosaicX86-64) | x86-64 decoding, AOT translation, translated artifacts and Darwin x86 runtime |
| [MosaicAndroid](https://github.com/CTRLZer0/MosaicAndroid) | Android package, DEX, JNI, ELF and Android runtime semantics |
| **MosaicXEC** | Guest-neutral XIR execution, optimization, scheduling, persistent execution knowledge and accelerator backends |

**MosaicX86-64 generates/translates x86 work, MosaicXEC executes/optimizes generic XIR workloads, and Mosaic orchestrates host/product resources.** MosaicXEC must never depend on MosaicX86-64.

## Capabilities

| Area | Status |
|---|---|
| Fixed-width XIR and structural validation | **Implemented** |
| Register/effect analysis, liveness and dataflow | **Implemented** |
| Conservative guest-memory footprint analysis | **Implemented** |
| Generational translation cache | **Implemented** |
| Trace profiling / planning / materialization | **Implemented experimental infrastructure** |
| Persistent adaptive evidence / stable trace remapping | **Implemented experimental infrastructure** |
| CPU scalar execution | **Implemented** |
| Static CPU superinstruction execution | **Implemented experimental fast path** |
| Adaptive profiler / scheduler / cost model | **Implemented experimental infrastructure** |
| Hot-block admission / ownership / memory hazards | **Implemented** |
| Virtual JIT metadata / gateway contracts | **Implemented experimental contracts** |
| Metal Hot / Dataflow / Stitched tiers | **Experimental on Apple platforms** |
| Persistent shared Metal state / async submission | **Experimental** |
| Metal 4 submission carrier | **Capability-gated / fail-closed groundwork** |
| CPU vs Metal benchmark tooling | **Available as an optional target** |

The Metal path is optional. `mosaicxec::core` remains usable without Apple frameworks or a GPU backend.

## Public CMake targets

- `mosaicxec::core` — XIR, analysis, CPU execution, cache/traces, profiling/scheduling, persistent adaptive state, ownership/hazards and Virtual JIT/gateway contracts.
- `mosaicxec::metal` — optional Metal execution tiers and adaptive Metal bridge.

Guest-specific translation targets intentionally live outside this repository.

## Execution policy

MosaicXEC does not require unrestricted writable executable CPU memory. Virtual JIT regions represent logical guest execution metadata while host backing remains ordinary non-executable data. CPU execution uses statically compiled code paths; Apple accelerator execution uses public Metal mechanisms.

The project does not require private platform APIs or jailbreak primitives.

Persistent adaptive state contains learned metadata only. It never serializes live stacks, registers, host pointers, executable mappings, Metal objects or in-flight resources.

## Build

### Requirements

- CMake **3.24+**
- C++20 toolchain
- Apple Metal/Foundation frameworks only when `MOSAICXEC_BUILD_METAL=ON` on Apple platforms

### Portable core

```bash
cmake -S . -B build -G Ninja \
  -DMOSAICXEC_BUILD_TESTS=ON \
  -DMOSAICXEC_BUILD_METAL=OFF
cmake --build build
ctest --test-dir build --output-on-failure
```

### Apple Metal backend

```bash
cmake -S . -B build-metal -G Ninja \
  -DMOSAICXEC_BUILD_TESTS=ON \
  -DMOSAICXEC_BUILD_METAL=ON
cmake --build build-metal
ctest --test-dir build-metal --output-on-failure
```

### Benchmark target

```bash
cmake -S . -B build-bench -G Ninja \
  -DMOSAICXEC_BUILD_METAL=ON \
  -DMOSAICXEC_BUILD_BENCHMARKS=ON
cmake --build build-bench --target mosaicxec-bench
```

Benchmark results should be treated as workload/device measurements, not universal performance claims.

## Embedding

MosaicXEC can be consumed with `add_subdirectory()` or installed as a CMake package.

```bash
cmake -S . -B build
cmake --build build
cmake --install build --prefix /path/to/prefix
```

A downstream project can then use:

```cmake
find_package(MosaicXEC CONFIG REQUIRED)
target_link_libraries(my_runtime PRIVATE mosaicxec::core)
```

On Apple platforms, hosts that already own a Metal device can inject it through `XECHostServices`; Mosaic uses this boundary to keep graphics and execution in one device-ownership domain.

Persistent knowledge follows the same ownership rule: XEC serializes a bounded versioned blob, while the embedding host owns filesystem/database storage, atomic publication and cache invalidation policy.

See **[Integration guide](docs/integration.md)** for the detailed host-service and dependency model and **[Persistent adaptive execution](docs/persistent-adaptive-execution.md)** for warm-start, DBT/emulator and storage contracts.

## Repository

| Path | Purpose |
|---|---|
| `include/mosaic/exec/` | Public XIR and portable execution contracts |
| `include/mosaic/gpuexec/` | Public GPU/Metal execution contracts |
| `src/` | Portable XEC implementation |
| `src/metal/` | Apple Metal backend implementation |
| `tests/` | Core, cache, execution and host-service contracts |
| `tools/xec-bench/` | CPU/Metal benchmark tooling |
| `cmake/` | Installable CMake package configuration |
| `docs/` | Embedding, architecture and licensing guidance |

## Documentation

- **[Integration guide](docs/integration.md)** — dependency direction, host services and embedding examples.
- **[Persistent adaptive execution](docs/persistent-adaptive-execution.md)** — content identities, warm-start evidence, trace remapping and DBT/emulator integration.
- **[Dual licensing](docs/DUAL_LICENSING.md)** — Community, Commercial and Private Preview channels.
- **[Contributor License Agreement](docs/legal/CONTRIBUTOR_LICENSE_AGREEMENT.md)** — contributor rights required to preserve dual licensing.
- **[Contributing](CONTRIBUTING.md)** — backend architecture and performance expectations.
- **[Security policy](SECURITY.md)** — private vulnerability reporting guidance.

## Engineering principles

MosaicXEC should remain generic, measurable and reusable. Guest-specific decode/ABI policy belongs in the frontend that owns that guest. New execution fast paths should preserve canonical XIR semantics, keep correctness fallbacks available, avoid unnecessary allocations or synchronization in hot paths, and earn complexity through measured improvements.

Persistent execution state follows the same rule: **persist evidence, not policy**. Runtime mappings and residency are ephemeral; content identity, measured behavior and stable trace topology may be retained when their semantic domain remains valid.

No backend is assumed to be faster by definition. Scheduling decisions should be driven by capability, residency and measured cost.

## Licensing

MosaicXEC follows the same three-channel licensing model as Mosaic for material whose copyright holders have granted the necessary rights:

- **Community:** MosaicXEC-owned source is available under **GNU Affero General Public License v3.0 only (`AGPL-3.0-only`)**.
- **Commercial / Professional:** authorized licensors may grant separate commercial or enterprise rights under [`LICENSE-COMMERCIAL.md`](LICENSE-COMMERCIAL.md) and an applicable Order Form.
- **Private Preview:** non-public prerelease/testing builds may be supplied under [`LICENSE-PRIVATE-PREVIEW.md`](LICENSE-PRIVATE-PREVIEW.md).

The commercial license covers only MosaicXEC-owned material. It does **not** grant rights to Mosaic, MosaicX86-64, MosaicAndroid, an embedding product, guest frontend code, Apple frameworks, platform SDKs or other separately licensed components unless expressly included by an authorized Licensor.

See [`docs/DUAL_LICENSING.md`](docs/DUAL_LICENSING.md) for the complete policy.
