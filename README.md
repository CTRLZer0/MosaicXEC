# MosaicXEC

MosaicXEC is a standalone heterogeneous execution infrastructure extracted from Mosaic's experimental XEC work.

The engine accepts validated XIR from reusable frontend/DBT contracts and provides portable CPU execution, translation caching, trace formation, adaptive scheduling telemetry, bounded hot-block admission, in-flight ownership and guest-memory hazard tracking. On Apple platforms an optional Metal backend can consume the same execution state through externally supplied host services.

## Embedding model

MosaicXEC is designed to be imported by compatibility layers, emulators, virtual CPUs, language runtimes and other applications. The host owns product lifecycle and platform resources; MosaicXEC owns execution semantics and backend policy.

```text
host / emulator / runtime
        |
  host services + DBT/frontend
        |
      XIR
        |
 translation cache + traces
        |
 profiler + adaptive scheduler
       / \
   CPU XEC  accelerator tiers
```

Mosaic consumes the project as external infrastructure while retaining its existing deep runtime adapters. In particular, Mosaic remains the owner of its process-wide Metal device and injects that device into MosaicXEC rather than allowing the backend to create a second one.

## Targets

- `mosaicxec::core` — XIR, CPU execution, cache/traces, scheduler, hazards, Virtual JIT metadata/gateway contracts.
- `mosaicxec::dbt` — optional reusable guest decoder-to-XIR frontend contract.
- `mosaicxec::metal` — optional Apple Metal execution backend (under extraction).

MosaicXEC uses public platform mechanisms only. Virtual JIT regions are logical guest execution metadata backed by host non-executable data; the project does not require unrestricted RWX CPU memory, private APIs or jailbreak primitives.

## Status

Research-grade / draft. Active extraction continues from `CTRLZer0/Mosaic#35` in `CTRLZer0/MosaicXEC#1`.

## License

GNU Affero General Public License v3.0 (`AGPL-3.0-only`).
