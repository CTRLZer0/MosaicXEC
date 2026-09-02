/*
 * MosaicXEC — prepared-program execution facade
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: high-level embedding surface for runtimes migrating from a JIT-style
 * compile/publish/call model. Frontends publish XIR once; XEC owns validation,
 * optimization, canonical AOT admission, trace segmentation, wave planning and
 * fallback selection.
 */
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <mosaic/exec/XECCanonicalAOTExecutor.h>
#include <mosaic/exec/XECCanonicalKernelPlan.h>
#include <mosaic/exec/XECExecutionPlanCache.h>
#include <mosaic/exec/XECWaveKernelPlan.h>

namespace mosaic::exec {

enum class XECPreparedExecutionTier : uint8_t {
    Replicated = 0,
    DispatchlessWave = 1,
    CanonicalAOT = 2,
    Hybrid = 3,
    TraceFast = 4,
};

enum class XECPreparedTraceSegmentKind : uint8_t {
    CanonicalAOT = 0,
    TraceFast,
    DispatchlessRegion,
    ReplicatedSpan,
};

struct XECPreparedTraceSegment {
    XECPreparedTraceSegmentKind kind = XECPreparedTraceSegmentKind::ReplicatedSpan;
    uint32_t startPC = 0;
    uint32_t instructionCount = 0;
    /// Canonical/dispatchless region index when the segment is region-backed.
    uint32_t regionIndex = 0;
};

struct XECPreparedProgramOptions {
    uint32_t boundaryLiveRegisterMask = 0xffffffffU;
    bool enableCanonicalAOT = true;
    bool enableDispatchlessWaves = true;
    bool enablePreparedTraceFastPath = true;
    /// Maximum number of uncovered instructions executed before XEC regains
    /// control and re-checks for a prepared fast segment. Zero means unbounded.
    uint32_t fallbackSliceInstructions = 64;
};

struct XECPreparedProgramStats {
    uint64_t sourceInstructions = 0;
    uint64_t optimizedFastOperations = 0;
    uint64_t elidedInstructions = 0;
    uint64_t foldedInstructions = 0;
    uint64_t canonicalCoveredOperations = 0;
    uint64_t waveGroupedOperations = 0;
    uint64_t waveSIMDPairOperations = 0;
    uint64_t traceFastInstructions = 0;
    uint32_t canonicalEnabledRegions = 0;
    uint32_t maximumParallelWidth = 0;
    uint32_t preparedTraceSegments = 0;
    bool executionPlanCacheHit = false;

    [[nodiscard]] double canonicalCoverage() const noexcept {
        return optimizedFastOperations == 0
            ? 0.0
            : static_cast<double>(canonicalCoveredOperations) /
                  static_cast<double>(optimizedFastOperations);
    }

    [[nodiscard]] double preparedFastCoverage() const noexcept {
        return sourceInstructions == 0
            ? 0.0
            : static_cast<double>(canonicalCoveredOperations + traceFastInstructions) /
                  static_cast<double>(sourceInstructions);
    }
};

struct XECPreparedExecutionTelemetry {
    XECPreparedExecutionTier tier = XECPreparedExecutionTier::Replicated;
    uint64_t canonicalInstructions = 0;
    uint64_t traceFastInstructions = 0;
    uint64_t dispatchlessInstructions = 0;
    uint64_t replicatedInstructions = 0;
    uint64_t fallbackInstructions = 0;
    uint32_t canonicalEntries = 0;
    uint32_t traceFastEntries = 0;
    uint32_t dispatchlessEntries = 0;
    uint32_t replicatedEntries = 0;
    uint32_t fallbackSegments = 0;
};

class XECPreparedProgram {
public:
    [[nodiscard]] bool valid() const noexcept { return static_cast<bool>(compiled_); }
    [[nodiscard]] const XECPreparedProgramStats& stats() const noexcept { return stats_; }
    [[nodiscard]] const XECPreparedProgramOptions& options() const noexcept { return options_; }
    [[nodiscard]] const XECCompiledProgram* compiled() const noexcept { return compiled_.get(); }
    [[nodiscard]] const XECCanonicalKernelPlan& canonicalPlan() const noexcept {
        return canonical_;
    }
    [[nodiscard]] const XECCanonicalAOTPlan& canonicalAOTPlan() const noexcept {
        return canonicalAOT_;
    }
    [[nodiscard]] const XECWaveKernelPlan& wavePlan() const noexcept { return wave_; }
    [[nodiscard]] std::span<const XECPreparedTraceSegment> traceSegments() const noexcept {
        return traceSegments_;
    }

private:
    friend class XECExecutionEngine;
    std::shared_ptr<const XECCompiledProgram> compiled_;
    XECCanonicalKernelPlan canonical_;
    XECCanonicalAOTPlan canonicalAOT_;
    XECWaveKernelPlan wave_;
    XECPreparedProgramOptions options_{};
    XECPreparedProgramStats stats_{};
    std::vector<XECPreparedTraceSegment> traceSegments_;
    /// Zero means no prepared segment starts at this PC; otherwise index + 1.
    std::vector<uint32_t> traceSegmentByPC_;
};

/// Reusable facade intended to be the default embedding API. A frontend lowers
/// guest work to XIR and calls prepare(); execution-tier details remain inside
/// XEC rather than leaking into every emulator/runtime integration.
class XECExecutionEngine {
public:
    explicit XECExecutionEngine(XECExecutionPlanCacheLimits limits = {});

    [[nodiscard]] bool prepare(
        std::span<const XIRInstruction> source,
        XECPreparedProgram& output,
        std::string& diagnostic,
        XECPreparedProgramOptions options = {});

    [[nodiscard]] XECExecutionResult execute(
        const XECPreparedProgram& program,
        std::span<std::byte> memory,
        XECMachineState& state,
        uint64_t instructionBudget,
        XECPreparedExecutionTelemetry* telemetry = nullptr) const;

    void clear();
    [[nodiscard]] XECExecutionPlanCacheSnapshot cacheSnapshot() const {
        return planCache_.snapshot();
    }

private:
    XECExecutionPlanCache planCache_;
};

}  // namespace mosaic::exec
