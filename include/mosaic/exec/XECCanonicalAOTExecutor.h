/*
 * MosaicXEC — canonical dispatchless AOT kernel execution
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: selects a bounded catalog of precompiled canonical kernels from
 * data-only structural plans. Covered kernels execute without per-XIR opcode
 * dispatch or virtual-register indexing in the kernel body. No executable code
 * is generated, rewritten or patched at runtime.
 */
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <mosaic/exec/XECCanonicalKernelPlan.h>
#include <mosaic/exec/XECVectorBackend.h>
#include <mosaic/exec/XECVectorState.h>

namespace mosaic::exec {

enum class XECCanonicalAOTKernelKind : uint8_t {
    None = 0,
    Recurrence8,
};

struct XECCanonicalAOTRegion {
    XECCanonicalAOTKernelKind kind = XECCanonicalAOTKernelKind::None;
    uint32_t canonicalRegionIndex = 0;
    uint32_t repetitionCount = 0;
    uint32_t coveredOperations = 0;
    uint64_t structuralHash = 0;
    bool enabled = false;
};

struct XECCanonicalAOTPlan {
    uint64_t executionPlanIdentity = 0;
    std::vector<XECCanonicalAOTRegion> regions;
    uint64_t coveredOperations = 0;
    uint32_t enabledRegions = 0;

    [[nodiscard]] bool empty() const noexcept { return regions.empty(); }
};

struct XECCanonicalAOTPackedResult {
    XECVectorBackend backend = XECVectorBackend::Scalar;
    std::array<XECStatus, kXECVectorStateLanes2> status = {
        XECStatus::BackendUnavailable,
        XECStatus::BackendUnavailable,
    };
    uint64_t kernelCoveredInstructionsPerContext = 0;

    [[nodiscard]] bool usedVectorBackend() const noexcept {
        return backend != XECVectorBackend::Scalar;
    }
};

/// Matches canonical regions against the finite signed kernel catalog. The
/// current catalog deliberately contains only patterns with a concrete measured
/// motivation; it must grow from trace evidence rather than opcode cartesian
/// products.
[[nodiscard]] bool buildXECCanonicalAOTPlan(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    XECCanonicalAOTPlan& output,
    std::string& diagnostic);

class XECCanonicalAOTCPUExecutor {
public:
    /// Executes one already-selected canonical region without converting a
    /// successful region boundary into BudgetExhausted. Prepared trace engines
    /// use this entry to keep architectural state logically resident while
    /// crossing multiple AOT/memory/control segments. It never falls back.
    [[nodiscard]] bool executeRegion(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        uint32_t regionIndex,
        XECMachineState& state) const noexcept;

    /// Single-context dispatchless execution with canonical live-ins pinned in
    /// host locals/registers. Unsupported regions fall back to replicated-8.
    [[nodiscard]] XECExecutionResult execute(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        std::span<std::byte> memory,
        XECMachineState& state,
        uint64_t instructionBudget) const;

    /// Two-context persistent-SoA execution. On NEON hosts the same canonical
    /// kernel operates directly on two 64-bit lanes while keeping temporaries in
    /// vector registers for the complete covered region.
    [[nodiscard]] XECCanonicalAOTPackedResult executePackedPair(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        std::span<std::byte> memory,
        XECVectorMachineState2& state,
        uint64_t instructionBudget) const;
};

}  // namespace mosaic::exec
