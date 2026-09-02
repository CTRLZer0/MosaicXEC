/*
 * Mosaic — XEC CPU execution tier
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: validates and executes XIR with statically compiled CPU primitives,
 * bounded superinstructions and predecoded straight-line regions. No runtime
 * CPU machine code is generated.
 * Changelog:
 * - 2026-09-02: add per-execution sparse guest-memory baseline execution.
 * - 2026-09-01: add optional guarded memoized execution tier.
 * - 2026-09-01: add session-unique plan identity for guarded memoization.
 * - 2026-09-01: expose optimized region live sets for guarded result caching.
 * - 2026-09-01: add liveness-driven XIR elision/folding metrics.
 * - 2026-09-01: add predecoded pure regions and constant-region collapse.
 * - 2026-09-01: generalize CPU superinstructions into bounded ALU/memory/branch families.
 * - 2026-08-31: initial CPU XEC compiler and executor.
 */
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <mosaic/exec/XECGuestMemory.h>
#include <mosaic/exec/XIR.h>

namespace mosaic::exec {

class XECRegionResultCache;

enum class XECDispatchKind : uint8_t {
    Scalar = 0,
    MovePairBinary,
    LoadBinaryStore,
    CompareBranch,
    PureRegion,
    ConstantRegion,
};

/// Compact predecoded operation used only inside validated pure regions. The
/// 24-byte public XIR ABI remains unchanged; this is an execution-side format.
struct XECFastOperation {
    uint64_t immediate = 0;
    uint8_t opcode = 0;
    uint8_t destination = 0;
    uint8_t source0 = 0;
    uint8_t source1 = 0;
};
static_assert(sizeof(XECFastOperation) == 16);

struct XECRegisterPatch {
    uint64_t value = 0;
    uint8_t index = 0;
};
static_assert(sizeof(XECRegisterPatch) == 16);

struct XECCompiledRegion {
    uint32_t startPC = 0;
    uint32_t instructionCount = 0;
    uint32_t operationOffset = 0;
    uint32_t operationCount = 0;
    uint32_t patchOffset = 0;
    uint32_t patchCount = 0;
    /// Exact register state required to reproduce this optimized pure region.
    /// Populated by the result-cache preparation pass; zero before preparation.
    uint32_t liveInRegisterMask = 0;
    /// Architecturally observable register state at the region boundary.
    uint32_t liveOutRegisterMask = 0xffffffffU;
    bool constant = false;
    /// Result memoization is enabled only after liveness has proven the region's
    /// live-in/live-out contract. Constant regions already have a stronger path.
    bool resultCacheEligible = false;
};

struct XECCompiledProgram {
    std::vector<XIRInstruction> instructions;
    std::vector<XECDispatchKind> dispatchByPC;
    /// Zero means no fused region starts at that PC; otherwise index + 1.
    std::vector<uint32_t> regionByPC;
    std::vector<XECCompiledRegion> regions;
    std::vector<XECFastOperation> fastOperations;
    std::vector<XECRegisterPatch> constantPatches;
    uint32_t superinstructionCount = 0;
    uint32_t fusedRegionCount = 0;
    uint32_t constantRegionCount = 0;
    uint64_t fusedInstructionCount = 0;
    /// Session-local identity assigned when result caching is prepared. It is
    /// never serialized and prevents process-local result-cache aliasing.
    uint64_t executionPlanIdentity = 0;
    /// Original pure XIR instructions proven unnecessary at runtime.
    uint64_t elidedInstructionCount = 0;
    /// Retained operations whose result was reduced to MoveImmediate.
    uint64_t foldedInstructionCount = 0;

    [[nodiscard]] bool empty() const noexcept { return instructions.empty(); }
};

class XECCompiler {
public:
    [[nodiscard]] static bool compile(std::span<const XIRInstruction> source,
                                      XECCompiledProgram& output,
                                      std::string& diagnostic);
};

class XECCPUExecutor {
public:
    /// Baseline optimized executor for a contiguous zero-based memory span.
    /// Kept untouched as the performance reference for existing workloads.
    [[nodiscard]] XECExecutionResult execute(const XECCompiledProgram& program,
                                             std::span<std::byte> memory,
                                             XECMachineState& state,
                                             uint64_t instructionBudget) const;

    /// Correctness-first guest-addressed execution path. Sparse/MMIO runtimes can
    /// supply callbacks while a directly mapped aperture remains callback-free.
    /// This overload intentionally executes scalar XIR until memory-aware fast
    /// tiers gain their own explicit contracts.
    [[nodiscard]] XECExecutionResult execute(const XECCompiledProgram& program,
                                             XECGuestMemory memory,
                                             XECMachineState& state,
                                             uint64_t instructionBudget) const;

    /// Optional pure-region result-memoization tier. It falls back to execute()
    /// whenever a region is ineligible, misses, or cannot consume a full region.
    [[nodiscard]] XECExecutionResult executeWithResultCache(
        const XECCompiledProgram& program,
        std::span<std::byte> memory,
        XECMachineState& state,
        uint64_t instructionBudget,
        XECRegionResultCache& resultCache) const;
};

}  // namespace mosaic::exec
