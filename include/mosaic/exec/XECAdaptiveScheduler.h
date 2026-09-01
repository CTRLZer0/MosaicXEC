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
#include <span>

#include <mosaic/exec/XECAdaptiveCostModel.h>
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
    XECProfiler profiler_;
    XECAdaptiveCostModel costModel_;
};

}  // namespace mosaic::exec
