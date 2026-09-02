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
#include <mosaic/exec/XECVectorBatchState.h>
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

struct XECCanonicalAOTBatchResult {
    XECVectorBackend backend = XECVectorBackend::Scalar;
    std::array<XECStatus, kXECVectorBatchMaxContexts> status = {};
    uint64_t kernelCoveredInstructionsPerContext = 0;
    uint32_t contextCount = 0;
    uint32_t vectorCount = 0;

    [[nodiscard]] bool usedVectorBackend() const noexcept {
        return backend != XECVectorBackend::Scalar && vectorCount != 0;
    }
};

[[nodiscard]] bool buildXECCanonicalAOTPlan(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    XECCanonicalAOTPlan& output,
    std::string& diagnostic);

class XECCanonicalAOTCPUExecutor {
public:
    /// Executes the current two-live-value kernel without touching architectural
    /// register storage, PC, steps or status. Prepared trace engines use this to
    /// keep hot live values resident across canonical/memory/control segments.
    [[nodiscard]] bool executeRegionValues(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        uint32_t regionIndex,
        uint64_t& slot0,
        uint64_t& slot1) const noexcept;

    /// Executes one already-selected canonical region without converting a
    /// successful region boundary into BudgetExhausted. It never falls back.
    [[nodiscard]] bool executeRegion(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        uint32_t regionIndex,
        XECMachineState& state) const noexcept;

    [[nodiscard]] XECExecutionResult execute(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        std::span<std::byte> memory,
        XECMachineState& state,
        uint64_t instructionBudget) const;

    [[nodiscard]] XECCanonicalAOTPackedResult executePackedPair(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        std::span<std::byte> memory,
        XECVectorMachineState2& state,
        uint64_t instructionBudget) const;

    /// Multi-vector canonical execution. Contexts remain in persistent SoA form;
    /// every adjacent context pair maps to one 128-bit vector. Widths 2/4/6/8
    /// use 1/2/3/4 independent vectors interleaved inside each recurrence step,
    /// exposing host ILP while amortizing one executor entry across the batch.
    [[nodiscard]] XECCanonicalAOTBatchResult executePackedBatch(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        std::span<std::byte> memory,
        XECVectorBatchState& state,
        uint64_t instructionBudget) const;
};

}  // namespace mosaic::exec
