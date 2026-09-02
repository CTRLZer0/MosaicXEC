/*
 * MosaicXEC — adaptive execution scheduler
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: one scheduling authority for basic blocks and materialized traces.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <span>
#include <unordered_map>

#include <mosaic/exec/XECAdaptiveCostModel.h>
#include <mosaic/exec/XECCPUExecutionShape.h>
#include <mosaic/exec/XECProfiler.h>

namespace mosaic::exec {

struct XECAdaptiveSchedulerConfig {
    XECAdaptiveCostConfig costModel{};
};

struct XECAdaptiveExecutionSample {
    XECBackendVariant variant = XECBackendVariant::CPU;
    XECSubmissionBackend submissionBackend = XECSubmissionBackend::CPU;
    size_t contextCount = 1;
    uint64_t executedInstructions = 0;
    size_t readyContexts = 1;
    bool resident = false;
    XECExecutionTiming timing{};
};

/// Factual CPU-shape timing. `dynamicInstructions` is the total real dynamic XIR
/// completed by the measured dispatch, so widths that complete different amounts
/// of work can be compared by normalized cost rather than raw latency alone.
struct XECCPUExecutionShapeSample {
    XECCPUExecutionShape shape{};
    uint32_t batchDepth = 1;
    uint64_t dynamicInstructions = 0;
    uint64_t elapsedNanoseconds = 0;
};

struct XECCPUExecutionShapeEstimate {
    uint64_t samples = 0;
    double estimatedBatchNanoseconds = 0.0;
    double estimatedNanosecondsPerXIR = 0.0;
    uint64_t bestBatchNanoseconds = 0;
};

enum class XECCPUExecutionShapeDecisionReason : uint8_t {
    SafeDefault = 0,
    MeasuredWinner,
    InsufficientEvidence,
};

struct XECCPUExecutionShapeDecision {
    XECCPUExecutionShape shape{};
    XECCPUExecutionShapeDecisionReason reason =
        XECCPUExecutionShapeDecisionReason::SafeDefault;
    double estimatedNanosecondsPerXIR = 0.0;
};

struct XECAdaptiveSchedulerEvidence {
    XECProfilerEvidence profiler{};
    XECAdaptiveCostEvidence costs{};
};

class XECAdaptiveScheduler {
public:
    explicit XECAdaptiveScheduler(XECAdaptiveSchedulerConfig config = {});

    [[nodiscard]] bool registerWorkload(
        XECWorkloadKey key,
        std::span<const XIRInstruction> program);
    [[nodiscard]] bool eraseWorkload(XECWorkloadKey key);
    void clear();

    [[nodiscard]] bool recordExecution(
        XECWorkloadKey key,
        const XECAdaptiveExecutionSample& sample);
    [[nodiscard]] bool recordCompilation(
        XECWorkloadKey key,
        XECBackendVariant variant,
        uint64_t elapsedNanoseconds);

    [[nodiscard]] std::optional<XECAdaptiveDecision> decide(
        XECWorkloadKey key,
        size_t contextCount,
        uint64_t expectedRemainingExecutions,
        const XECVariantAvailability& availability) const;

    /// Records one measured canonical CPU throughput shape. This evidence is
    /// runtime-scoped in this PR: persistent backend evidence keeps its existing
    /// stable format until real emulator workloads establish a durable CPU-shape
    /// persistence schema.
    [[nodiscard]] bool recordCPUExecutionShape(
        XECWorkloadKey key,
        const XECCPUExecutionShapeSample& sample);

    [[nodiscard]] std::optional<XECCPUExecutionShapeEstimate> estimateCPUExecutionShape(
        XECWorkloadKey key,
        XECCPUExecutionShape shape,
        uint32_t batchDepth) const;

    /// Chooses the measured throughput winner among shapes that fit the currently
    /// ready contexts. Selection is based on ns / real dynamic XIR, not dispatch
    /// latency, so x3 and x4 remain comparable even though they complete 24 vs 32
    /// contexts per parallel wave. With no trustworthy evidence the conservative
    /// Vector4 x1 shape is returned.
    [[nodiscard]] std::optional<XECCPUExecutionShapeDecision> decideCPUExecutionShape(
        XECWorkloadKey key,
        size_t readyContexts,
        uint32_t batchDepth,
        XECCPUExecutionShapeAvailability availability = {}) const;

    [[nodiscard]] std::optional<XECWorkloadTelemetry> telemetry(
        XECWorkloadKey key) const;
    [[nodiscard]] std::optional<XECCostEstimate> estimate(
        XECWorkloadKey key,
        XECBackendVariant variant,
        XECSubmissionBackend backend,
        size_t contextCount) const;

    [[nodiscard]] std::optional<XECAdaptiveSchedulerEvidence> snapshotEvidence(
        XECWorkloadKey key) const;
    /// Restores factual history into an already-registered workload. The
    /// current scheduler still recomputes backend policy from the restored data.
    [[nodiscard]] bool restoreEvidence(
        XECWorkloadKey key,
        const XECAdaptiveSchedulerEvidence& evidence,
        uint64_t costSampleCap = 16);

    // Existing block-oriented API remains source compatible.
    [[nodiscard]] bool registerBlock(XECBlockKey key,
                                     std::span<const XIRInstruction> program) {
        return registerWorkload(xecWorkloadKey(key), program);
    }
    [[nodiscard]] bool eraseBlock(XECBlockKey key) {
        return eraseWorkload(xecWorkloadKey(key));
    }
    [[nodiscard]] bool recordExecution(XECBlockKey key,
                                       const XECAdaptiveExecutionSample& sample) {
        return recordExecution(xecWorkloadKey(key), sample);
    }
    [[nodiscard]] bool recordCompilation(XECBlockKey key,
                                         XECBackendVariant variant,
                                         uint64_t elapsedNanoseconds) {
        return recordCompilation(xecWorkloadKey(key), variant, elapsedNanoseconds);
    }
    [[nodiscard]] std::optional<XECAdaptiveDecision> decide(
        XECBlockKey key,
        size_t contexts,
        uint64_t remaining,
        const XECVariantAvailability& availability) const {
        return decide(xecWorkloadKey(key), contexts, remaining, availability);
    }
    [[nodiscard]] std::optional<XECBlockTelemetry> telemetry(XECBlockKey key) const {
        return profiler_.snapshot(key);
    }
    [[nodiscard]] std::optional<XECCostEstimate> estimate(
        XECBlockKey key,
        XECBackendVariant variant,
        XECSubmissionBackend backend,
        size_t contexts) const {
        return estimate(xecWorkloadKey(key), variant, backend, contexts);
    }

private:
    struct CPUShapeKey {
        XECWorkloadKey workload{};
        XECCPUX8Topology topology = XECCPUX8Topology::Vector4;
        uint32_t macroWidth = 1;
        uint32_t batchDepthBucket = 1;
        [[nodiscard]] bool operator==(const CPUShapeKey&) const noexcept = default;
    };
    struct CPUShapeKeyHash {
        [[nodiscard]] size_t operator()(const CPUShapeKey&) const noexcept;
    };
    struct CPUShapeStats {
        uint64_t samples = 0;
        double ewmaBatchNanoseconds = 0.0;
        double ewmaNanosecondsPerXIR = 0.0;
        uint64_t bestBatchNanoseconds = 0;
    };

    [[nodiscard]] static uint32_t cpuShapeBatchDepthBucket(uint32_t batchDepth) noexcept;

    XECProfiler profiler_;
    XECAdaptiveCostModel costModel_;
    XECAdaptiveCostConfig cpuShapeConfig_{};
    mutable std::shared_mutex cpuShapeMutex_;
    std::unordered_map<CPUShapeKey, CPUShapeStats, CPUShapeKeyHash> cpuShapeCosts_;
};

}  // namespace mosaic::exec
