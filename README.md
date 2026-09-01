# MosaicXEC

MosaicXEC is a standalone heterogeneous execution infrastructure extracted from Mosaic's experimental XEC work.

The engine accepts validated XIR from external frontends and provides portable CPU execution, translation caching, trace formation, adaptive scheduling telemetry, bounded hot-block admission, in-flight ownership and guest-memory hazard tracking. On Apple platforms an optional Metal backend consumes the same execution state through externally supplied host services.

## Repository boundary

The current Mosaic execution stack is intentionally split by responsibility:

```text
Mosaic
  product/runtime orchestration, loader, process, signing, graphics ownership
       |\
       | \
       |  +--> MosaicX86-64
       |       x86-64 decoding, translation, AOT artifacts and translated runtime
       |
       +-----> MosaicXEC
               generic execution/optimization infrastructure
```

**MosaicX86-64 generates/translates work, MosaicXEC executes/optimizes generic XIR workloads, and Mosaic orchestrates host/product resources.**

MosaicXEC does not own an x86 decoder or a DBT product. `CTRLZer0/MosaicX86-64` is the owner of the x86-64 TranslationEngine, AOT compiler and translated runtime. Other emulators, VMs or compatibility layers can provide their own frontends without depending on MosaicX86-64.

## Embedding model

```text
frontend / emulator / virtual CPU / translator
                    |
                   XIR
                    |
              MosaicXEC core
     cache / traces / profiler / scheduler
               /              \
          CPU XEC        accelerator tiers
                    |
              host services
```

The embedding application owns product lifecycle and platform resources. MosaicXEC owns execution semantics and backend policy. Mosaic remains the owner of its process-wide Metal device and injects that device through `XECHostServices` rather than allowing XEC to create a second graphics ownership domain.

## Targets

- `mosaicxec::core` — XIR, CPU execution, translation cache, traces, profiler/scheduler, hazards and Virtual JIT/gateway contracts.
- `mosaicxec::metal` — optional Apple Metal Hot/Dataflow/Stitched execution backend.

Guest-ISA translation targets deliberately live outside MosaicXEC. In the Mosaic ecosystem the x86-64 implementation is `CTRLZer0/MosaicX86-64`.

MosaicXEC uses public platform mechanisms only. Virtual JIT regions are logical guest execution metadata backed by host non-executable data; the project does not require unrestricted RWX CPU memory, private APIs or jailbreak primitives.

## Status

Research-grade / draft. Active extraction continues from `CTRLZer0/Mosaic#35` in `CTRLZer0/MosaicXEC#1`.

## License

GNU Affero General Public License v3.0 (`AGPL-3.0-only`).
