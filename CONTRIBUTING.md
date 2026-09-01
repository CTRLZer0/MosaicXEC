# Contributing to MosaicXEC

MosaicXEC welcomes contributions to the guest-neutral execution core, XIR analysis, CPU execution, scheduling, trace infrastructure and optional accelerator backends.

The project is intentionally separated from guest-specific translators. Contributions should strengthen reusable execution machinery without pulling frontend or product ownership back into the engine.

## Read first

Before contributing, review:

- [`README.md`](README.md) for ownership and public targets;
- [`docs/integration.md`](docs/integration.md) for dependency direction and host-service integration; and
- [`docs/DUAL_LICENSING.md`](docs/DUAL_LICENSING.md) for the repository licensing model.

## Architecture rules

Contributions should preserve these boundaries:

- XIR and execution/optimization infrastructure belong in MosaicXEC;
- guest ISA decoders, guest OS ABI policy and translator-specific semantics belong in their frontend repositories;
- Mosaic product lifecycle, signing, loader/process policy and graphics-device ownership remain host concerns;
- MosaicXEC must not depend on MosaicX86-64 or another guest frontend; and
- host resources should enter through narrow service contracts rather than reverse dependencies.

## Execution correctness

Fast paths must preserve canonical XIR semantics. Changes to liveness, dataflow, traces, superinstructions or Metal lowering should retain deterministic fallback behavior and exact trap/step/control-flow semantics.

When adding an optimization:

- state the invariant that makes the transformation safe;
- keep trap and externally observable effects explicit;
- avoid eliding memory/control-flow semantics;
- include contract coverage for edge cases; and
- prefer shared analysis over backend-local duplicate logic.

## Performance work

Performance complexity should be justified by measurements. Prefer changes that:

- reduce repeated work in hot paths;
- reuse compiled artifacts, buffers and submission structures;
- avoid unnecessary allocations, copies and CPU/GPU synchronization;
- preserve bounded caches and admission policies; and
- expose enough telemetry to determine when an optimization is actually beneficial.

Do not assume Metal, CPU superinstructions or any other tier is universally faster. The scheduler and cost model should remain evidence-driven.

## Platform policy

MosaicXEC must not require private platform APIs, jailbreak primitives, unrestricted RWX mappings or runtime-generated writable executable CPU pages. Virtual JIT functionality represents guest execution metadata and routing contracts, not a mechanism for bypassing host executable-memory policy.

## Contributor License Agreement

MosaicXEC uses the Mosaic dual-licensing model. External contributions therefore require acceptance of [`docs/legal/CONTRIBUTOR_LICENSE_AGREEMENT.md`](docs/legal/CONTRIBUTOR_LICENSE_AGREEMENT.md) before merge so the contributor keeps copyright while granting the project sufficient rights to distribute accepted contributions under Community, Commercial and Private Preview terms.

A pull request alone is not CLA acceptance unless the repository later enables an explicitly reviewed electronic acceptance workflow. Until then, maintainers must obtain a durable written acceptance before merging an external contribution.

The CLA does not grant rights over host applications, guest frontends, Apple frameworks, SDK material or any other third-party component the contributor does not own.

## Pull requests

A good pull request explains:

1. which reusable XEC contract or backend behavior changes;
2. the correctness invariant;
3. why the work belongs in the generic engine;
4. hot-path or memory-lifetime implications; and
5. tests and, for performance changes, measurements performed.

Prefer focused changes that can be reviewed independently.

## Licensing

Community releases of MosaicXEC-owned source use `AGPL-3.0-only`. Authorized licensors may separately offer MosaicXEC-owned material under the repository's Commercial or Private Preview terms. Third-party material retains its original rights and license requirements.

By contributing, you must have the right to submit the material and, for external contributions, satisfy the CLA process described above.
