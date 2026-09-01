/*
 * MosaicXEC — adaptive execution cost model
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECAdaptiveCostModel.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <mutex>

namespace mosaic::exec {
namespace {

[[nodiscard]] size_t mixHash(size_t seed, size_t value) noexcept {
    return seed ^ (value + static_cast<size_t>(0x9e3779b97f4a7c15ULL) +
                   (seed << 6U) + (seed >> 2U));
}

void updateEWMA(double& value, uint64_t sample, double weight) noexcept {
    if (sample == 0) return;
    if (value == 0.0)
        value = static_cast<double>(sample);
    else
        value = weight * static_cast<double>(sample) + (1.0 - weight) * value;
}

[[nodiscard]] std::array<XECBackendVariant, 3> variants(size_t contexts) noexcept {
    if (contexts == 1) {
        return {XECBackendVariant::MetalDataflow,
                XECBackendVariant::MetalStitched,
                XECBackendVariant::MetalHot};
    }
    return {XECBackendVariant::MetalStitched,
            XECBackendVariant::MetalHot,
            XECBackendVariant::MetalDataflow};
}

constexpr std::array<XECSubmissionBackend, 2> kSubmissions = {
    XECSubmissionBackend::ClassicMetal,
    XECSubmissionBackend::Metal4,
};

[[nodiscard]] XECMetalBackendAvailability availabilityFor(
    XECSubmissionBackend backend,
    const XECVariantAvailability& availability) noexcept {
    if (backend == XECSubmissionBackend::Metal4) return availability.metal4;
    if (backend != XECSubmissionBackend::ClassicMetal) return {};

    auto result = availability.classicMetal;
    result.submission = result.submission || availability.metalHot ||
                        availability.metalDataflow || availability.metalStitched;
    result.metalHot = result.metalHot || availability.metalHot;
    result.metalDataflow = result.metalDataflow || availability.metalDataflow;
    result.metalStitched = result.metalStitched || availability.metalStitched;
    result.metalHotResident = result.metalHotResident || availability.metalHotResident;
    result.metalDataflowResident =
        result.metalDataflowResident || availability.metalDataflowResident;
    result.metalStitchedResident =
        result.metalStitchedResident || availability.metalStitchedResident;
    return result;
}

[[nodiscard]] bool candidateAvailable(
    XECBackendVariant variant,
    XECSubmissionBackend backend,
    const XECVariantAvailability& availability) noexcept {
    if (variant == XECBackendVariant::CPU)
        return backend == XECSubmissionBackend::CPU && availability.cpu;
    if (backend == XECSubmissionBackend::CPU) return false;

    const auto metal = availabilityFor(backend, availability);
    if (!metal.submission) return false;
    switch (variant) {
        case XECBackendVariant::MetalHot: return metal.metalHot;
        case XECBackendVariant::MetalDataflow: return metal.metalDataflow;
        case XECBackendVariant::MetalStitched: return metal.metalStitched;
        case XECBackendVariant::CPU: return false;
    }
    return false;
}

[[nodiscard]] bool candidateResident(
    XECBackendVariant variant,
    XECSubmissionBackend backend,
    const XECVariantAvailability& availability) noexcept {
    if (variant == XECBackendVariant::CPU) return true;
    const auto metal = availabilityFor(backend, availability);
    switch (variant) {
        case XECBackendVariant::MetalHot: return metal.metalHotResident;
        case XECBackendVariant::MetalDataflow: return metal.metalDataflowResident;
        case XECBackendVariant::MetalStitched: return metal.metalStitchedResident;
        case XECBackendVariant::CPU: return true;
    }
    return false;
}

}  // namespace

XECAdaptiveCostModel::XECAdaptiveCostModel(XECAdaptiveCostConfig config)
    : config_(config) {
    if (!(config_.ewmaWeight > 0.0 && config_.ewmaWeight <= 1.0))
        config_.ewmaWeight = 0.20;
    if (!(config_.minimumSpeedupRatio >= 1.0) ||
        !std::isfinite(config_.minimumSpeedupRatio))
        config_.minimumSpeedupRatio = 1.05;
    if (config_.minimumSamplesForWinner == 0) config_.minimumSamplesForWinner = 1;
}

size_t XECAdaptiveCostModel::SampleKeyHash::operator()(
    const SampleKey& key) const noexcept {
    size_t hash = XECWorkloadKeyHash{}(key.workload);
    hash = mixHash(hash, static_cast<size_t>(key.variant));
    hash = mixHash(hash, static_cast<size_t>(key.submissionBackend));
    return mixHash(hash, key.contextBucket);
}

size_t XECAdaptiveCostModel::CompileKeyHash::operator()(
    const CompileKey& key) const noexcept {
    return mixHash(XECWorkloadKeyHash{}(key.workload),
                   static_cast<size_t>(key.variant));
}

uint32_t XECAdaptiveCostModel::contextBucket(size_t contextCount) noexcept {
    if (contextCount <= 1) return 1;
    uint32_t bucket = 1;
    while (bucket < contextCount && bucket < (1U << 30U)) bucket <<= 1U;
    return bucket;
}

bool XECAdaptiveCostModel::recordExecution(
    XECWorkloadKey workload,
    XECBackendVariant variant,
    XECSubmissionBackend backend,
    size_t contexts,
    uint64_t elapsed) {
    return recordExecutionTiming(workload, variant, backend, contexts,
                                 {.endToEndNanoseconds = elapsed});
}

bool XECAdaptiveCostModel::recordExecutionTiming(
    XECWorkloadKey workload,
    XECBackendVariant variant,
    XECSubmissionBackend backend,
    size_t contexts,
    const XECExecutionTiming& timing) {
    if (contexts == 0 || timing.endToEndNanoseconds == 0 ||
        ((variant == XECBackendVariant::CPU) !=
         (backend == XECSubmissionBackend::CPU)))
        return false;

    std::unique_lock lock(mutex_);
    auto& stats = samples_[{workload, variant, backend, contextBucket(contexts)}];
    updateEWMA(stats.ewmaNanoseconds, timing.endToEndNanoseconds, config_.ewmaWeight);
    updateEWMA(stats.ewmaSubmissionNanoseconds, timing.submissionNanoseconds,
               config_.ewmaWeight);
    updateEWMA(stats.ewmaQueueNanoseconds, timing.queueNanoseconds, config_.ewmaWeight);
    updateEWMA(stats.ewmaGPUNanoseconds, timing.gpuNanoseconds, config_.ewmaWeight);
    stats.bestNanoseconds = stats.samples
        ? std::min(stats.bestNanoseconds, timing.endToEndNanoseconds)
        : timing.endToEndNanoseconds;
    if (stats.samples != std::numeric_limits<uint64_t>::max()) ++stats.samples;
    return true;
}

bool XECAdaptiveCostModel::recordCompilation(
    XECWorkloadKey workload,
    XECBackendVariant variant,
    uint64_t elapsed) {
    if (variant == XECBackendVariant::CPU || elapsed == 0) return false;
    std::unique_lock lock(mutex_);
    auto& stats = compileCosts_[{workload, variant}];
    updateEWMA(stats.ewmaNanoseconds, elapsed, config_.ewmaWeight);
    if (stats.samples != std::numeric_limits<uint64_t>::max()) ++stats.samples;
    return true;
}

std::optional<XECCostEstimate> XECAdaptiveCostModel::estimate(
    XECWorkloadKey workload,
    XECBackendVariant variant,
    XECSubmissionBackend backend,
    size_t contexts) const {
    if (contexts == 0 ||
        ((variant == XECBackendVariant::CPU) !=
         (backend == XECSubmissionBackend::CPU)))
        return std::nullopt;

    std::shared_lock lock(mutex_);
    const auto sample = samples_.find(
        {workload, variant, backend, contextBucket(contexts)});
    if (sample == samples_.end() || sample->second.samples == 0)
        return std::nullopt;

    double compileCost = 0.0;
    uint64_t compileSamples = 0;
    const auto compile = compileCosts_.find({workload, variant});
    if (compile != compileCosts_.end()) {
        compileCost = compile->second.ewmaNanoseconds;
        compileSamples = compile->second.samples;
    }

    const auto& stats = sample->second;
    return XECCostEstimate{
        .samples = stats.samples,
        .estimatedBatchNanoseconds = stats.ewmaNanoseconds,
        .estimatedSubmissionNanoseconds = stats.ewmaSubmissionNanoseconds,
        .estimatedQueueNanoseconds = stats.ewmaQueueNanoseconds,
        .estimatedGPUNanoseconds = stats.ewmaGPUNanoseconds,
        .bestBatchNanoseconds = stats.bestNanoseconds,
        .compilationNanoseconds = compileCost,
        .compilationSamples = compileSamples,
    };
}

XECAdaptiveDecision XECAdaptiveCostModel::decide(
    XECWorkloadKey workload,
    size_t contexts,
    uint64_t executionCount,
    uint64_t remaining,
    const XECVariantAvailability& availability) const {
    if (contexts == 0) return {.reason = XECAdaptiveDecisionReason::CPUOnly};

    if (!availability.cpu) {
        for (const auto variant : variants(contexts)) {
            for (const auto backend : kSubmissions) {
                if (candidateAvailable(variant, backend, availability)) {
                    return {.variant = variant,
                            .submissionBackend = backend,
                            .reason = XECAdaptiveDecisionReason::CPUOnly};
                }
            }
        }
        return {.reason = XECAdaptiveDecisionReason::CPUOnly};
    }

    const auto cpu = estimate(workload, XECBackendVariant::CPU,
                              XECSubmissionBackend::CPU, contexts);
    if (!cpu || cpu->samples < config_.minimumSamplesForWinner)
        return {.reason = XECAdaptiveDecisionReason::CPUWarmup};

    if (executionCount >= config_.explorationAfterExecutions) {
        for (const auto variant : variants(contexts)) {
            for (const auto backend : kSubmissions) {
                if (!candidateAvailable(variant, backend, availability)) continue;
                const auto candidate = estimate(workload, variant, backend, contexts);
                if (!candidate || candidate->samples < config_.minimumSamplesForWinner) {
                    return {.variant = variant,
                            .submissionBackend = backend,
                            .reason = XECAdaptiveDecisionReason::Exploration,
                            .probe = true,
                            .estimatedBatchNanoseconds = cpu->estimatedBatchNanoseconds};
                }
            }
        }
    }

    XECBackendVariant winner = XECBackendVariant::CPU;
    XECSubmissionBackend winnerBackend = XECSubmissionBackend::CPU;
    double winnerCost = cpu->estimatedBatchNanoseconds;
    bool measuredAlternative = false;

    for (const auto variant : variants(contexts)) {
        for (const auto backend : kSubmissions) {
            if (!candidateAvailable(variant, backend, availability)) continue;
            const auto candidate = estimate(workload, variant, backend, contexts);
            if (!candidate || candidate->samples < config_.minimumSamplesForWinner) continue;
            measuredAlternative = true;

            double cost = candidate->estimatedBatchNanoseconds;
            if (!candidateResident(variant, backend, availability)) {
                if (candidate->compilationSamples == 0 || remaining == 0) continue;
                cost += candidate->compilationNanoseconds /
                        static_cast<double>(remaining);
            }
            if (cost < winnerCost) {
                winnerCost = cost;
                winner = variant;
                winnerBackend = backend;
            }
        }
    }

    if (winner == XECBackendVariant::CPU) {
        return {.reason = measuredAlternative
                              ? XECAdaptiveDecisionReason::InsufficientSpeedup
                              : XECAdaptiveDecisionReason::CPUOnly,
                .estimatedBatchNanoseconds = cpu->estimatedBatchNanoseconds};
    }

    if (winnerCost > cpu->estimatedBatchNanoseconds / config_.minimumSpeedupRatio) {
        return {.reason = XECAdaptiveDecisionReason::InsufficientSpeedup,
                .estimatedBatchNanoseconds = cpu->estimatedBatchNanoseconds};
    }

    return {.variant = winner,
            .submissionBackend = winnerBackend,
            .reason = XECAdaptiveDecisionReason::MeasuredWinner,
            .estimatedBatchNanoseconds = winnerCost};
}

void XECAdaptiveCostModel::eraseWorkload(XECWorkloadKey workload) {
    std::unique_lock lock(mutex_);
    for (auto it = samples_.begin(); it != samples_.end();) {
        it = it->first.workload == workload ? samples_.erase(it) : ++it;
    }
    for (auto it = compileCosts_.begin(); it != compileCosts_.end();) {
        it = it->first.workload == workload ? compileCosts_.erase(it) : ++it;
    }
}

void XECAdaptiveCostModel::clear() {
    std::unique_lock lock(mutex_);
    samples_.clear();
    compileCosts_.clear();
}

}  // namespace mosaic::exec
