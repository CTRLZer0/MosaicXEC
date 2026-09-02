/*
 * MosaicXEC — canonical CPU macro-lane execution
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: hierarchical CPU throughput layer above canonical x2/x4/x6/x8
 * batches. Up to four persistent workers execute independent canonical batches
 * concurrently. The layer never generates host code and only admits work that
 * is proven canonical-only for the requested budget; memory/fallback work stays
 * outside this executor until hazard ownership is explicit.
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

enum class XECCanonicalMacroLaneWaitMode : uint8_t {
    Park = 0,
    Spin,
};

struct XECCanonicalMacroLanePoolOptions {
    XECCanonicalMacroLaneWaitMode waitMode = XECCanonicalMacroLaneWaitMode::Park;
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

/// Persistent four-worker executor. execute() is intentionally serialized per
/// pool instance; callers that need independent scheduling domains should own
/// independent pools. Spin mode is intended for saturated throughput windows;
/// Park mode avoids burning CPU while idle.
class XECCanonicalMacroLanePool {
public:
    explicit XECCanonicalMacroLanePool(
        XECCanonicalMacroLanePoolOptions options = {});
    ~XECCanonicalMacroLanePool();

    XECCanonicalMacroLanePool(const XECCanonicalMacroLanePool&) = delete;
    XECCanonicalMacroLanePool& operator=(const XECCanonicalMacroLanePool&) = delete;
    XECCanonicalMacroLanePool(XECCanonicalMacroLanePool&&) = delete;
    XECCanonicalMacroLanePool& operator=(XECCanonicalMacroLanePool&&) = delete;

    [[nodiscard]] XECCanonicalMacroLaneDispatchResult execute(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        std::span<std::byte> memory,
        std::span<const XECCanonicalMacroLaneSubmission> submissions,
        uint64_t instructionBudget);

    [[nodiscard]] uint32_t workerCount() const noexcept {
        return kXECCanonicalMacroLaneCount;
    }
    [[nodiscard]] XECCanonicalMacroLaneWaitMode waitMode() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace mosaic::exec
