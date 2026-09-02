/*
 * MosaicXEC — canonical CPU macro-lane execution
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: hierarchical CPU throughput layer above canonical x2/x4/x6/x8
 * batches. Lane zero executes inline on the calling thread while three
 * persistent workers execute the remaining independent macro-lanes. This keeps
 * the direct x8 path in the hierarchy instead of paying a mandatory thread
 * handoff for the first lane. The layer never generates host code and only
 * admits work proven canonical-only for the requested budget; memory/fallback
 * work stays outside this executor until hazard ownership is explicit.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#include <mosaic/exec/XECCanonicalAOTExecutor.h>

namespace mosaic::exec {

inline constexpr uint32_t kXECCanonicalMacroLaneCount = 4;
inline constexpr uint32_t kXECCanonicalMacroLanePersistentWorkerCount =
    kXECCanonicalMacroLaneCount - 1U;

enum class XECCanonicalMacroLaneWaitMode : uint8_t {
    Park = 0,
    Spin,
};

struct XECCanonicalMacroLanePoolOptions {
    XECCanonicalMacroLaneWaitMode waitMode = XECCanonicalMacroLaneWaitMode::Park;
    /// Default x8 topology used by execute() when the caller does not supply an
    /// adaptive per-dispatch override.
    XECCanonicalAOTX8Mode x8Mode = XECCanonicalAOTX8Mode::Vector4;
};

/// One macro-lane owns a sequence of independent persistent SoA batches. A
/// single state can contain 2/4/6/8 contexts; the x8 path is the primary
/// throughput configuration. State storage remains owned by the caller.
struct XECCanonicalMacroLaneSubmission {
    XECVectorBatchState* states = nullptr;
    size_t stateCount = 0;
};

enum class XECCanonicalMacroLaneDispatchStatus : uint8_t {
    Success = 0,
    InvalidArguments,
    Busy,
    NonCanonicalWork,
    WorkerFailure,
};

struct XECCanonicalMacroLaneResult {
    uint64_t completedBatches = 0;
    uint64_t dynamicInstructions = 0;
    uint64_t contexts = 0;
    uint32_t vectorBatches = 0;
    bool usedVectorBackend = false;
    bool succeeded = false;
};

struct XECCanonicalMacroLaneDispatchResult {
    XECCanonicalMacroLaneDispatchStatus status =
        XECCanonicalMacroLaneDispatchStatus::InvalidArguments;
    std::array<XECCanonicalMacroLaneResult, kXECCanonicalMacroLaneCount> lanes{};
    uint64_t dynamicInstructions = 0;
    uint64_t contexts = 0;
    uint32_t activeMacroLanes = 0;

    [[nodiscard]] bool succeeded() const noexcept {
        return status == XECCanonicalMacroLaneDispatchStatus::Success;
    }
};

/// Hierarchical four-lane executor. Lane zero runs inline on execute()'s caller
/// and lanes one through three use persistent workers. execute() is serialized
/// per pool instance; callers that need independent scheduling domains should
/// own independent pools. On Apple platforms the persistent workers explicitly
/// adopt the creator thread's QoS class so delegation does not silently demote
/// synchronous execution. Spin mode is intended for saturated throughput
/// windows; Park mode avoids burning CPU while idle. The pool stores a default
/// x8 topology, while the overload accepting `x8Mode` lets the adaptive scheduler
/// change topology per dispatch without rebuilding persistent worker threads.
class XECCanonicalMacroLanePool {
public:
    explicit XECCanonicalMacroLanePool(
        XECCanonicalMacroLanePoolOptions options = {});
    ~XECCanonicalMacroLanePool();

    XECCanonicalMacroLanePool(const XECCanonicalMacroLanePool&) = delete;
    XECCanonicalMacroLanePool& operator=(const XECCanonicalMacroLanePool&) = delete;
    XECCanonicalMacroLanePool(XECCanonicalMacroLanePool&&) = delete;
    XECCanonicalMacroLanePool& operator=(XECCanonicalMacroLanePool&&) = delete;

    /// Executes with the pool's default x8 topology.
    [[nodiscard]] XECCanonicalMacroLaneDispatchResult execute(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        std::span<std::byte> memory,
        std::span<const XECCanonicalMacroLaneSubmission> submissions,
        uint64_t instructionBudget);

    /// Executes with an explicit per-dispatch x8 topology. Macro width remains
    /// the submission count, so an adaptive decision can be applied directly as
    /// `(decision.shape.topology, decision.shape.macroWidth)` without pool/thread
    /// reconstruction.
    [[nodiscard]] XECCanonicalMacroLaneDispatchResult execute(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        std::span<std::byte> memory,
        std::span<const XECCanonicalMacroLaneSubmission> submissions,
        uint64_t instructionBudget,
        XECCanonicalAOTX8Mode x8Mode);

    /// Logical macro-lane capacity, including the caller-inline first lane.
    [[nodiscard]] uint32_t workerCount() const noexcept {
        return kXECCanonicalMacroLaneCount;
    }
    [[nodiscard]] uint32_t persistentWorkerCount() const noexcept {
        return kXECCanonicalMacroLanePersistentWorkerCount;
    }
    [[nodiscard]] bool firstLaneRunsInline() const noexcept { return true; }
    [[nodiscard]] XECCanonicalMacroLaneWaitMode waitMode() const noexcept;
    [[nodiscard]] XECCanonicalAOTX8Mode x8Mode() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace mosaic::exec
