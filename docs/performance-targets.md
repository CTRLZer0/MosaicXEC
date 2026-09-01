# MosaicXEC CPU performance targets

This branch targets the removal of interpreter overhead from the CPU tier. The long-term stretch goal is 1,000 M equivalent XIR instructions/s on suitable straight-line workloads, but no throughput claim is accepted until measured on physical hardware.

The optimization order is:

1. validate once at compile time;
2. hoist runtime-invariant checks out of execution;
3. fuse maximal safe straight-line regions;
4. update PC/step bookkeeping once per fused region;
5. predecode compact operations and eliminate repeated opcode/register validation;
6. apply constant/copy folding and safe local dead-work elimination;
7. preserve scalar fallbacks for partial budgets, arbitrary entry PCs, memory traps and control-flow edges;
8. benchmark scalar, fused and AOT-native-reference paths separately.

The CPU fast path never allocates executable memory and never emits host machine code at runtime.
