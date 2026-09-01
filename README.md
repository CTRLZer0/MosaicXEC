# MosaicXEC

**MosaicXEC (eXecution Compilation)** is an experimental, reusable heterogeneous execution backend for dynamic guest-code workloads such as emulators, virtual machines, binary translators, language runtimes, compatibility layers, and Mosaic itself.

The project originated in the experimental XEC work developed in [`CTRLZer0/Mosaic` pull request #35](https://github.com/CTRLZer0/Mosaic/pull/35). That pull request remains intact; this repository is the standalone home for continued backend development.

## Goals

- expose a host-independent execution core rather than a Mosaic-specific subsystem;
- keep one fixed-width intermediate representation (**XIR**) shared by CPU and accelerator tiers;
- provide adaptive, measured backend selection instead of assuming GPU execution is faster;
- support generational invalidation for self-modifying and dynamic guest code;
- make CPU execution, Metal execution, tracing, profiling, and translation-cache components independently reusable;
- require no jailbreak, private API, or unrestricted executable-memory mapping;
- remain suitable for AOT-hosted applications and public Apple platform mechanisms.

## Architecture

```text
host frontend / emulator / runtime / Mosaic adapter
                     |
                  XEC API
                     |
                    XIR
                     |
 validation / effects / liveness / dataflow
                     |
 translation cache + edge profiler + trace planner
                     |
       adaptive profiler / cost model / scheduler
          /              |               \
     CPU XEC        Metal tiers       future tiers
```

The **host owns guest decoding and integration policy**. MosaicXEC owns backend-neutral XIR analysis, execution planning, telemetry, scheduling, and accelerator execution.

## Integration model

MosaicXEC is intended to be embedded as a library. A host provides a frontend that lowers its guest ISA or bytecode into XIR, supplies guest memory/context storage, and feeds invalidation events into the generational translation layer. The same backend can therefore serve an emulator, DBT runtime, language VM, compatibility layer, or Mosaic without carrying Mosaic-specific loader/process/UI dependencies.

## Status

Research-grade. The initial standalone port is being extracted from Mosaic PR #35 and deliberately separates reusable backend code from Mosaic loader, process, graphics-ownership, UI, and launch-policy integrations.

## License

AGPL-3.0.
