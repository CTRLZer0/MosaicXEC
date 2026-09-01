# Security Policy

MosaicXEC executes externally supplied intermediate representation and manages shared guest execution state across CPU and optional accelerator backends. Reports involving XIR validation, bounds safety, cache identity, memory hazards, ownership or execution-state isolation are security-sensitive.

## Reporting a vulnerability

Please do **not** publish exploit details in a public issue.

Use GitHub's private vulnerability reporting / Security Advisory flow for this repository when available. If private reporting is not exposed by GitHub, contact a project maintainer through an existing private channel before sharing technical details publicly.

A useful report includes:

- the affected revision and component;
- a minimal XIR program or host-service setup that reproduces the issue;
- expected versus observed behavior;
- whether the issue affects CPU, Metal or both;
- memory-safety, isolation or host-control-flow impact; and
- any proposed mitigation.

## Security-sensitive areas

Particular care is expected around:

- structural XIR validation and instruction accounting;
- translation-cache identity and generation invalidation;
- trace materialization and cross-block metadata;
- guest-memory range arithmetic;
- in-flight context ownership and memory-hazard tracking;
- hot-block/artifact lifetime and reuse;
- Metal buffer sizing, context indexing and asynchronous retirement;
- host-service pointer ownership; and
- Virtual JIT region/gateway metadata.

## Executable-memory invariant

MosaicXEC does not require unrestricted writable executable host CPU memory. Reports showing that a MosaicXEC path can create or rely on RWX / runtime-generated writable executable CPU mappings are especially important.

## Supported versions

MosaicXEC is experimental and currently supports the active development line rather than stable release branches.

## Disclosure

Please allow maintainers reasonable time to reproduce, patch and coordinate a fix before public disclosure. Security fixes should strengthen generic validation, ownership or execution invariants rather than special-case one workload.