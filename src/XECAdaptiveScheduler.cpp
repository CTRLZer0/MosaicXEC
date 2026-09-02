/*
 * MosaicXEC — adaptive execution scheduler
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECAdaptiveScheduler.h>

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

void updateEWMA(double& value, double sample, double weight) noexcept {
    if (!(sample > 0.0) || !std::isfinite(sample)) return;
    if (value == 0.0)
        value = sample;
    else
        value = weight * sample + (1.0 - weight) * value;
}

constexpr std::array<XECCPUX8Topology, 3> kCPUTopologies = {
    XECCPUX8Topology::Vector4,
    XECCPUX8Topology::HybridVector3Scalar2,
    XECCPUX8Topology::HybridVector2Scalar4,
};

[[nodiscard]] XECCPUX8Topology safeTopology(
    const XECCPUExecutionShapeAvailability& availability) noexcept {
    for (const auto topology : kCPUTopologies) {
        if (availability.allows(topology)) return topology;
    }
    return XECCPUX8Topology::Vector4;
}

}  // namespace

XECAdaptiveScheduler::XECAdaptiveScheduler(XECAdaptiveSchedulerConfig config)
    : costModel_(config.costModel), cpuShapeConfig_(config.costModel) {
    if (!(cpuShapeConfig_.ewmaWeight > 0.0 && cpuShapeConfig_.ewmaWeight <= 1.0))
        cpuShapeConfig_.ewmaWeight = 0.20;
    if (cpuShapeConfig_.minimumSamplesForWinner == 0)
        cpuShapeConfig_.minimumSamplesForWinner = 1;
}

size_t XECAdaptiveScheduler::CPUShapeKeyHash::operator()(
    const CPUShapeKey& key) const noexcept {
    size_t hash = XECWorkloadKeyHash{}(key.workload);
    hash = mixHash(hash, static_cast<size_t>(key.topology));
    hash = mixHash(hash, key.macroWidth);
    return mixHash(hash, key.batchDepthBucket);
}

uint32_t XECAdaptiveScheduler::cpuShapeBatchDepthBucket(uint32_t batchDepth) noexcept {
    if (batchDepth <= 1) return 1;
    uint32_t bucket = 1;
    while (bucket < batchDepth && bucket < (1U << 30U)) bucket <<= 1U;
    return bucket;
}

bool XECAdaptiveScheduler::registerWorkload(
    XECWorkloadKey key,
    std::span<const XIRInstruction> program) {
    return profiler_.registerWorkload(key, program);
}

bool XECAdaptiveScheduler::eraseWorkload(XECWorkloadKey key) {
    const bool erased = profiler_.eraseWorkload(key);
    costModel_.eraseWorkload(key);
    std::unique_lock lock(cpuShapeMutex_);
    for (auto it = cpuShapeCosts_.begin(); it != cpuShapeCosts_.end();) {
        it = it->first.workload == key ? cpuShapeCosts_.erase(it) : ++it;
    }
    return erased;
}

void XECAdaptiveScheduler::clear() {
    profiler_.clear();
    costModel_.clear();
    std::unique_lock lock(cpuShapeMutex_);
    cpuShapeCosts_.clear();
}

bool XECAdaptiveScheduler::recordExecution(
    XECWorkloadKey key,
    const XECAdaptiveExecutionSample& sample) {
    if (sample.contextCount == 0 || sample.timing.endToEndNanoseconds == 0)
        return false;

    const size_t ready = std::max(sample.readyContexts, sample.contextCount);
    const bool metal = sample.variant != XECBackendVariant::CPU;
    XECSubmissionBackend backend = sample.submissionBackend;
    if (metal && backend == XECSubmissionBackend::CPU)
        backend = XECSubmissionBackend::ClassicMetal;
    if (!metal && backend != XECSubmissionBackend::CPU) return false;

    if (!profiler_.recordExecution(key, metal, sample.executedInstructions,
                                   ready, metal && sample.resident))
        return false;

    return costModel_.recordExecutionTiming(
        key, sample.variant, backend, sample.contextCount, sample.timing);
}

bool XECAdaptiveScheduler::recordCompilation(
    XECWorkloadKey key,
    XECBackendVariant variant,
    uint64_t elapsedNanoseconds) {
    if (!profiler_.snapshot(key).has_value()) return false;
    return costModel_.recordCompilation(key, variant, elapsedNanoseconds);
}

std::optional<XECAdaptiveDecision> XECAdaptiveScheduler::decide(
    XECWorkloadKey key,
    size_t contextCount,
    uint64_t expectedRemainingExecutions,
    const XECVariantAvailability& availability) const {
    if (contextCount == 0) return std::nullopt;
    const auto workload = profiler_.snapshot(key);
    if (!workload.has_value()) return std::nullopt;
    return costModel_.decide(key, contextCount, workload->executionCount,
                             expectedRemainingExecutions, availability);
}

bool XECAdaptiveScheduler::recordCPUExecutionShape(
    XECWorkloadKey key,
    const XECCPUExecutionShapeSample& sample) {
    if (!profiler_.snapshot(key).has_value() || !sample.shape.valid() ||
        sample.batchDepth == 0 || sample.dynamicInstructions == 0 ||
        sample.elapsedNanoseconds == 0)
        return false;

    const double normalized = static_cast<double>(sample.elapsedNanoseconds) /
                              static_cast<double>(sample.dynamicInstructions);
    if (!(normalized > 0.0) || !std::isfinite(normalized)) return false;

    std::unique_lock lock(cpuShapeMutex_);
    auto& stats = cpuShapeCosts_[{
        .workload = key,
        .topology = sample.shape.topology,
        .macroWidth = sample.shape.macroWidth,
        .batchDepthBucket = cpuShapeBatchDepthBucket(sample.batchDepth),
    }];
    updateEWMA(stats.ewmaBatchNanoseconds,
               static_cast<double>(sample.elapsedNanoseconds),
               cpuShapeConfig_.ewmaWeight);
    updateEWMA(stats.ewmaNanosecondsPerXIR, normalized,
               cpuShapeConfig_.ewmaWeight);
    stats.bestBatchNanoseconds = stats.samples
        ? std::min(stats.bestBatchNanoseconds, sample.elapsedNanoseconds)
        : sample.elapsedNanoseconds;
    if (stats.samples != std::numeric_limits<uint64_t>::max()) ++stats.samples;
    return true;
}

std::optional<XECCPUExecutionShapeEstimate>
XECAdaptiveScheduler::estimateCPUExecutionShape(
    XECWorkloadKey key,
    XECCPUExecutionShape shape,
    uint32_t batchDepth) const {
    if (!shape.valid() || batchDepth == 0) return std::nullopt;
    std::shared_lock lock(cpuShapeMutex_);
    const auto found = cpuShapeCosts_.find({
        .workload = key,
        .topology = shape.topology,
        .macroWidth = shape.macroWidth,
        .batchDepthBucket = cpuShapeBatchDepthBucket(batchDepth),
    });
    if (found == cpuShapeCosts_.end() || found->second.samples == 0)
        return std::nullopt;
    return XECCPUExecutionShapeEstimate{
        .samples = found->second.samples,
        .estimatedBatchNanoseconds = found->second.ewmaBatchNanoseconds,
        .estimatedNanosecondsPerXIR = found->second.ewmaNanosecondsPerXIR,
        .bestBatchNanoseconds = found->second.bestBatchNanoseconds,
    };
}

std::optional<XECCPUExecutionShapeDecision>
XECAdaptiveScheduler::decideCPUExecutionShape(
    XECWorkloadKey key,
    size_t readyContexts,
    uint32_t batchDepth,
    XECCPUExecutionShapeAvailability availability) const {
    if (!profiler_.snapshot(key).has_value() || readyContexts < 8 || batchDepth == 0)
        return std::nullopt;

    availability.maximumMacroWidth = std::clamp(availability.maximumMacroWidth, 1U, 4U);
    const uint32_t readyWidth = static_cast<uint32_t>(
        std::min<size_t>(4, readyContexts / 8U));
    const uint32_t maximumWidth = std::min(availability.maximumMacroWidth, readyWidth);
    if (maximumWidth == 0) return std::nullopt;

    bool anyTopology = false;
    for (const auto topology : kCPUTopologies)
        anyTopology = anyTopology || availability.allows(topology);
    if (!anyTopology) return std::nullopt;

    const XECCPUExecutionShape fallback{
        .topology = safeTopology(availability),
        .macroWidth = 1,
    };
    const uint32_t bucket = cpuShapeBatchDepthBucket(batchDepth);

    bool sawEvidence = false;
    bool foundWinner = false;
    XECCPUExecutionShape winner = fallback;
    double winnerCost = std::numeric_limits<double>::infinity();

    std::shared_lock lock(cpuShapeMutex_);
    for (uint32_t width = 1; width <= maximumWidth; ++width) {
        for (const auto topology : kCPUTopologies) {
            if (!availability.allows(topology)) continue;
            const auto found = cpuShapeCosts_.find({
                .workload = key,
                .topology = topology,
                .macroWidth = width,
                .batchDepthBucket = bucket,
            });
            if (found == cpuShapeCosts_.end() || found->second.samples == 0) continue;
            sawEvidence = true;
            if (found->second.samples < cpuShapeConfig_.minimumSamplesForWinner)
                continue;
            const double cost = found->second.ewmaNanosecondsPerXIR;
            if (cost > 0.0 && std::isfinite(cost) && cost < winnerCost) {
                winnerCost = cost;
                winner = {.topology = topology, .macroWidth = width};
                foundWinner = true;
            }
        }
    }

    if (!foundWinner) {
        return XECCPUExecutionShapeDecision{
            .shape = fallback,
            .reason = sawEvidence
                ? XECCPUExecutionShapeDecisionReason::InsufficientEvidence
                : XECCPUExecutionShapeDecisionReason::SafeDefault,
        };
    }

    return XECCPUExecutionShapeDecision{
        .shape = winner,
        .reason = XECCPUExecutionShapeDecisionReason::MeasuredWinner,
        .estimatedNanosecondsPerXIR = winnerCost,
    };
}

std::optional<XECWorkloadTelemetry> XECAdaptiveScheduler::telemetry(
    XECWorkloadKey key) const {
    return profiler_.snapshot(key);
}

std::optional<XECCostEstimate> XECAdaptiveScheduler::estimate(
    XECWorkloadKey key,
    XECBackendVariant variant,
    XECSubmissionBackend backend,
    size_t contextCount) const {
    return costModel_.estimate(key, variant, backend, contextCount);
}

std::optional<XECAdaptiveSchedulerEvidence> XECAdaptiveScheduler::snapshotEvidence(
    XECWorkloadKey key) const {
    const auto profilerEvidence = profiler_.snapshotEvidence(key);
    if (!profilerEvidence.has_value()) return std::nullopt;
    return XECAdaptiveSchedulerEvidence{
        .profiler = *profilerEvidence,
        .costs = costModel_.snapshotEvidence(key),
    };
}

bool XECAdaptiveScheduler::restoreEvidence(
    XECWorkloadKey key,
    const XECAdaptiveSchedulerEvidence& evidence,
    uint64_t costSampleCap) {
    if (!profiler_.snapshot(key).has_value()) return false;
    if (!costModel_.restoreEvidence(key, evidence.costs, costSampleCap)) return false;
    return profiler_.restoreEvidence(key, evidence.profiler);
}

}  // namespace mosaic::exec
