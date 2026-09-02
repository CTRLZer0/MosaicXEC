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
#include <cstddef>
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

/// Static x8 execution topology. Vector4 preserves the validated four-NEON-vector
/// kernel. The hybrid modes deliberately move the last 2 or 4 contexts onto the
/// scalar integer pipelines while the remaining contexts stay on NEON. They are
/// still compile-time host code: no runtime machine-code generation is involved.
enum class XECCanonicalAOTX8Mode : uint8_t {
    Vector4 = 0,
    HybridVector3Scalar2,
    HybridVector2Scalar4,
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

/// Immutable process-local proof that a start PC and exact instruction budget
/// are covered entirely by already-enabled canonical AOT regions. It is built
/// once from immutable prepared plans and then reused by hot multi-context
/// queues. The object owns only data/indices; it never owns executable memory.
class XECCanonicalAOTBatchPath {
public:
    XECCanonicalAOTBatchPath() = default;
    XECCanonicalAOTBatchPath(XECCanonicalAOTBatchPath&&) noexcept = default;
    XECCanonicalAOTBatchPath& operator=(XECCanonicalAOTBatchPath&&) noexcept = default;
    XECCanonicalAOTBatchPath(const XECCanonicalAOTBatchPath&) = delete;
    XECCanonicalAOTBatchPath& operator=(const XECCanonicalAOTBatchPath&) = delete;

    [[nodiscard]] bool valid() const noexcept { return valid_; }
    [[nodiscard]] uint64_t startPC() const noexcept { return startPC_; }
    [[nodiscard]] uint64_t endPC() const noexcept { return endPC_; }
    [[nodiscard]] uint64_t instructionBudget() const noexcept {
        return instructionBudget_;
    }
    [[nodiscard]] std::size_t regionCount() const noexcept {
        return regionIndices_.size();
    }

private:
    friend bool buildXECCanonicalAOTBatchPath(
        const XECCompiledProgram&,
        const XECCanonicalKernelPlan&,
        const XECCanonicalAOTPlan&,
        uint64_t,
        uint64_t,
        XECCanonicalAOTBatchPath&,
        std::string&);
    friend class XECCanonicalAOTCPUExecutor;

    const XECCompiledProgram* program_ = nullptr;
    const XECCanonicalKernelPlan* canonical_ = nullptr;
    const XECCanonicalAOTPlan* plan_ = nullptr;
    uint64_t executionPlanIdentity_ = 0;
    uint64_t startPC_ = 0;
    uint64_t endPC_ = 0;
    uint64_t instructionBudget_ = 0;
    std::vector<uint32_t> regionIndices_;
    bool valid_ = false;
};

/// Compact result for exact prepared batch execution. Unlike the general batch
/// result it does not duplicate per-lane status values that already live in the
/// architectural state. `completed` means the exact prepared path consumed its
/// full budget without fallback.
struct XECCanonicalAOTPreparedBatchResult {
    XECVectorBackend backend = XECVectorBackend::Scalar;
    uint64_t kernelCoveredInstructionsPerContext = 0;
    uint32_t contextCount = 0;
    uint32_t vectorCount = 0;
    bool completed = false;

    [[nodiscard]] bool usedVectorBackend() const noexcept {
        return backend != XECVectorBackend::Scalar && vectorCount != 0;
    }
};

/// Result for a homogeneous prepared stream. The executor validates the complete
/// stream before modifying any state, then reuses one bound path/topology across
/// every batch. This is the persistent-worker entry used to remove repeated path
/// binding/result construction from sustained macro-lane queues.
struct XECCanonicalAOTPreparedStreamResult {
    XECVectorBackend backend = XECVectorBackend::Scalar;
    uint64_t kernelCoveredInstructionsPerContext = 0;
    uint64_t completedBatches = 0;
    uint32_t contextCount = 0;
    uint32_t vectorCount = 0;
    bool completed = false;

    [[nodiscard]] bool usedVectorBackend() const noexcept {
        return backend != XECVectorBackend::Scalar && vectorCount != 0;
    }
};

[[nodiscard]] bool buildXECCanonicalAOTPlan(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    XECCanonicalAOTPlan& output,
    std::string& diagnostic);

/// Builds an exact no-fallback batch path. Preparation may allocate and is
/// intentionally outside the execution hot path. `program`, `canonical`, and
/// `plan` must remain alive and immutable while the returned path is reused.
[[nodiscard]] bool buildXECCanonicalAOTBatchPath(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& plan,
    uint64_t startPC,
    uint64_t instructionBudget,
    XECCanonicalAOTBatchPath& output,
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

    /// Executes a previously proven canonical-only path. It never falls back or
    /// touches guest memory. Invalid/divergent state fails closed before any
    /// region executes. `x8Mode` changes only the static host execution topology
    /// for eight-context Recurrence8 regions; other widths remain vector-only.
    [[nodiscard]] XECCanonicalAOTPreparedBatchResult executePreparedPackedBatch(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        const XECCanonicalAOTBatchPath& path,
        XECVectorBatchState& state,
        XECCanonicalAOTX8Mode x8Mode = XECCanonicalAOTX8Mode::Vector4) const noexcept;

    /// Executes many homogeneous prepared batches after validating the complete
    /// stream up front. No batch is modified when validation fails. Once admitted,
    /// path binding and mode selection are shared across the whole stream.
    [[nodiscard]] XECCanonicalAOTPreparedStreamResult executePreparedPackedStream(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        const XECCanonicalAOTBatchPath& path,
        std::span<XECVectorBatchState> states,
        XECCanonicalAOTX8Mode x8Mode = XECCanonicalAOTX8Mode::Vector4) const noexcept;
};

}  // namespace mosaic::exec
