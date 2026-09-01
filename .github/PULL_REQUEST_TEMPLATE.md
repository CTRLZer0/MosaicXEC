## Summary

Describe the reusable XEC execution, analysis, scheduling or backend change introduced by this PR.

## Architecture

- [ ] The change is guest-ISA neutral.
- [ ] Guest decoder / ABI policy was not pulled into MosaicXEC.
- [ ] Host/product ownership remains behind explicit service contracts.
- [ ] No reverse dependency on MosaicX86-64 or another frontend was introduced.

## Correctness

- [ ] Canonical XIR semantics are preserved.
- [ ] Trap, control-flow and memory side effects remain observable where required.
- [ ] New fast paths retain a deterministic correctness fallback where practical.
- [ ] Cache/artifact identity and generation behavior were considered.

## Platform policy

- [ ] No private platform API or jailbreak primitive was introduced.
- [ ] No unrestricted RWX or runtime-generated writable executable CPU mapping is required.

## Validation

List contract tests and platform checks performed.

## Performance

For hot-path or accelerator changes, include relevant measurements or explain why the change is performance-neutral.
