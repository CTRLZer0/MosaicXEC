/*
 * MosaicXEC — adaptive execution scheduler
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECAdaptiveScheduler.h>

#include <algorithm>

namespace mosaic::exec {

XECAdaptiveScheduler::XECAdaptiveScheduler(XECAdaptiveSchedulerConfig config)
    : costModel_(config.costModel) {}

bool XECAdaptiveScheduler::registerWorkload(
    XECWorkloadKey key,
    std::span<const XIRInstruction> program) {
    return profiler_.registerWorkload(key, program);
}

bool XECAdaptiveScheduler::eraseWorkload(XECWorkloadKey key) {
    const bool erased = profiler_.eraseWorkload(key);
    costModel_.eraseWorkload(key);
    return erased;
}

void XECAdaptiveScheduler::clear() {
    profiler_.clear();
    costModel_.clear();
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
