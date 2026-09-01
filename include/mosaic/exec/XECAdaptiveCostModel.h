/*
 * MosaicXEC — adaptive execution cost model
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: measured backend cost model shared by basic blocks and traces.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include <mosaic/exec/XECBackend.h>
#include <mosaic/exec/XECWorkload.h>

namespace mosaic::exec {

enum class XECAdaptiveDecisionReason : uint8_t {
    CPUWarmup = 0,
    CPUOnly,
    Exploration,
    MeasuredWinner,
    InsufficientSpeedup,
};

struct XECMetalBackendAvailability {
    bool submission = false;
    bool metalHot = false;
    bool metalDataflow = false;
    bool metalStitched = false;
    bool metalHotResident = false;
    bool metalDataflowResident = false;
    bool metalStitchedResident = false;
};

struct XECVariantAvailability {
    bool cpu = true;
    XECMetalBackendAvailability classicMetal{};
    XECMetalBackendAvailability metal4{};
    bool metalHot = false;
    bool metalDataflow = false;
    bool metalHotResident = false;
    bool metalDataflowResident = false;
    bool metalStitched = false;
    bool metalStitchedResident = false;
};

struct XECAdaptiveCostConfig {
    uint64_t explorationAfterExecutions = 32;
    uint64_t minimumSamplesForWinner = 3;
    double ewmaWeight = 0.20;
    double minimumSpeedupRatio = 1.05;
};

struct XECExecutionTiming {
    uint64_t endToEndNanoseconds = 0;
    uint64_t submissionNanoseconds = 0;
    uint64_t queueNanoseconds = 0;
    uint64_t gpuNanoseconds = 0;
};

struct XECCostEstimate {
    uint64_t samples = 0;
    double estimatedBatchNanoseconds = 0.0;
    double estimatedSubmissionNanoseconds = 0.0;
    double estimatedQueueNanoseconds = 0.0;
    double estimatedGPUNanoseconds = 0.0;
    uint64_t bestBatchNanoseconds = 0;
    double compilationNanoseconds = 0.0;
    uint64_t compilationSamples = 0;
};

/// Stable factual timing sample suitable for persistence. This is evidence, not
/// a cached scheduling decision: the current cost model still recomputes policy.
struct XECCostEvidenceSample {
    XECBackendVariant variant = XECBackendVariant::CPU;
    XECSubmissionBackend submissionBackend = XECSubmissionBackend::CPU;
    uint32_t contextBucket = 1;
    uint64_t samples = 0;
    double estimatedBatchNanoseconds = 0.0;
    double estimatedSubmissionNanoseconds = 0.0;
    double estimatedQueueNanoseconds = 0.0;
    double estimatedGPUNanoseconds = 0.0;
    uint64_t bestBatchNanoseconds = 0;
};

struct XECCompilationEvidenceSample {
    XECBackendVariant variant = XECBackendVariant::MetalHot;
    uint64_t samples = 0;
    double estimatedNanoseconds = 0.0;
};

struct XECAdaptiveCostEvidence {
    std::vector<XECCostEvidenceSample> executionSamples;
    std::vector<XECCompilationEvidenceSample> compilationSamples;
};

struct XECAdaptiveDecision {
    XECBackendVariant variant = XECBackendVariant::CPU;
    XECSubmissionBackend submissionBackend = XECSubmissionBackend::CPU;
    XECAdaptiveDecisionReason reason = XECAdaptiveDecisionReason::CPUWarmup;
    bool probe = false;
    double estimatedBatchNanoseconds = 0.0;
};

class XECAdaptiveCostModel {
public:
    explicit XECAdaptiveCostModel(XECAdaptiveCostConfig config = {});

    [[nodiscard]] bool recordExecution(
        XECWorkloadKey workload,
        XECBackendVariant variant,
        XECSubmissionBackend submissionBackend,
        size_t contextCount,
        uint64_t elapsedNanoseconds);

    [[nodiscard]] bool recordExecutionTiming(
        XECWorkloadKey workload,
        XECBackendVariant variant,
        XECSubmissionBackend submissionBackend,
        size_t contextCount,
        const XECExecutionTiming& timing);

    [[nodiscard]] bool recordCompilation(
        XECWorkloadKey workload,
        XECBackendVariant variant,
        uint64_t elapsedNanoseconds);

    [[nodiscard]] std::optional<XECCostEstimate> estimate(
        XECWorkloadKey workload,
        XECBackendVariant variant,
        XECSubmissionBackend submissionBackend,
        size_t contextCount) const;

    [[nodiscard]] XECAdaptiveCostEvidence snapshotEvidence(
        XECWorkloadKey workload) const;
    /// Merge historical evidence. sampleCap limits restored confidence while
    /// preserving the measured estimates so new samples can adapt quickly.
    [[nodiscard]] bool restoreEvidence(
        XECWorkloadKey workload,
        const XECAdaptiveCostEvidence& evidence,
        uint64_t sampleCap = 16);

    [[nodiscard]] XECAdaptiveDecision decide(
        XECWorkloadKey workload,
        size_t contextCount,
        uint64_t executionCount,
        uint64_t expectedRemainingExecutions,
        const XECVariantAvailability& availability) const;

    void eraseWorkload(XECWorkloadKey workload);
    void clear();

    // Basic-block compatibility wrappers.
    [[nodiscard]] bool recordExecution(XECBlockKey block, XECBackendVariant variant,
        XECSubmissionBackend backend, size_t contexts, uint64_t elapsed) {
        return recordExecution(xecWorkloadKey(block), variant, backend, contexts, elapsed);
    }
    [[nodiscard]] bool recordExecutionTiming(XECBlockKey block, XECBackendVariant variant,
        XECSubmissionBackend backend, size_t contexts, const XECExecutionTiming& timing) {
        return recordExecutionTiming(xecWorkloadKey(block), variant, backend, contexts, timing);
    }
    [[nodiscard]] bool recordCompilation(XECBlockKey block, XECBackendVariant variant,
        uint64_t elapsed) {
        return recordCompilation(xecWorkloadKey(block), variant, elapsed);
    }
    [[nodiscard]] std::optional<XECCostEstimate> estimate(XECBlockKey block,
        XECBackendVariant variant, XECSubmissionBackend backend, size_t contexts) const {
        return estimate(xecWorkloadKey(block), variant, backend, contexts);
    }
    [[nodiscard]] XECAdaptiveDecision decide(XECBlockKey block, size_t contexts,
        uint64_t count, uint64_t remaining, const XECVariantAvailability& availability) const {
        return decide(xecWorkloadKey(block), contexts, count, remaining, availability);
    }
    void eraseBlock(XECBlockKey block) { eraseWorkload(xecWorkloadKey(block)); }

private:
    struct SampleKey {
        XECWorkloadKey workload{};
        XECBackendVariant variant = XECBackendVariant::CPU;
        XECSubmissionBackend submissionBackend = XECSubmissionBackend::CPU;
        uint32_t contextBucket = 1;
        [[nodiscard]] bool operator==(const SampleKey&) const noexcept = default;
    };
    struct SampleKeyHash { [[nodiscard]] size_t operator()(const SampleKey&) const noexcept; };
    struct SampleStats {
        uint64_t samples = 0;
        double ewmaNanoseconds = 0.0;
        double ewmaSubmissionNanoseconds = 0.0;
        double ewmaQueueNanoseconds = 0.0;
        double ewmaGPUNanoseconds = 0.0;
        uint64_t bestNanoseconds = 0;
    };
    struct CompileKey {
        XECWorkloadKey workload{};
        XECBackendVariant variant = XECBackendVariant::CPU;
        [[nodiscard]] bool operator==(const CompileKey&) const noexcept = default;
    };
    struct CompileKeyHash { [[nodiscard]] size_t operator()(const CompileKey&) const noexcept; };
    struct CompileStats { uint64_t samples = 0; double ewmaNanoseconds = 0.0; };

    [[nodiscard]] static uint32_t contextBucket(size_t contextCount) noexcept;

    XECAdaptiveCostConfig config_{};
    mutable std::shared_mutex mutex_;
    std::unordered_map<SampleKey, SampleStats, SampleKeyHash> samples_;
    std::unordered_map<CompileKey, CompileStats, CompileKeyHash> compileCosts_;
};

}  // namespace mosaic::exec
