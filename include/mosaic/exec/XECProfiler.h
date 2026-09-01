/*
 * MosaicXEC — execution workload profiler
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: thread-safe factual telemetry for block and trace workloads. Policy is
 * intentionally kept in XECAdaptiveCostModel.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <span>
#include <unordered_map>

#include <mosaic/exec/XECWorkload.h>
#include <mosaic/exec/XIRAnalysis.h>

namespace mosaic::exec {

struct XECProfilerEvidence {
    uint64_t executionCount = 0;
    uint64_t executedInstructions = 0;
    uint64_t cpuExecutions = 0;
    uint64_t metalExecutions = 0;
    size_t maximumReadyContexts = 0;
};

struct XECWorkloadTelemetry {
    XECWorkloadKey key;
    XIRProgramProfile profile;
    uint64_t executionCount = 0;
    uint64_t executedInstructions = 0;
    uint64_t cpuExecutions = 0;
    uint64_t metalExecutions = 0;
    size_t maximumReadyContexts = 0;
    bool metalProgramResident = false;
};

struct XECBlockTelemetry {
    XECBlockKey key;
    XIRProgramProfile profile;
    uint64_t executionCount = 0;
    uint64_t executedInstructions = 0;
    uint64_t cpuExecutions = 0;
    uint64_t metalExecutions = 0;
    size_t maximumReadyContexts = 0;
    bool metalProgramResident = false;
};

class XECProfiler {
public:
    [[nodiscard]] bool registerWorkload(XECWorkloadKey key,
                                        std::span<const XIRInstruction> program);
    [[nodiscard]] bool eraseWorkload(XECWorkloadKey key);

    [[nodiscard]] bool recordExecution(XECWorkloadKey key,
                                       bool metalExecution,
                                       uint64_t executedInstructions,
                                       size_t readyContexts,
                                       bool metalProgramResident);

    [[nodiscard]] std::optional<XECWorkloadTelemetry> snapshot(
        XECWorkloadKey key) const;
    [[nodiscard]] std::optional<XECProfilerEvidence> snapshotEvidence(
        XECWorkloadKey key) const;
    /// Merges factual historical counters into an already-registered workload.
    /// Residency is deliberately excluded because it is process-local state.
    [[nodiscard]] bool restoreEvidence(XECWorkloadKey key,
                                       const XECProfilerEvidence& evidence);
    [[nodiscard]] size_t workloadCount() const;
    void clear();

    // Compatibility surface for existing basic-block frontends.
    [[nodiscard]] bool registerBlock(XECBlockKey key,
                                     std::span<const XIRInstruction> program) {
        return registerWorkload(xecWorkloadKey(key), program);
    }
    [[nodiscard]] bool eraseBlock(XECBlockKey key) {
        return eraseWorkload(xecWorkloadKey(key));
    }
    [[nodiscard]] bool recordExecution(XECBlockKey key,
                                       bool metalExecution,
                                       uint64_t executedInstructions,
                                       size_t readyContexts,
                                       bool metalProgramResident) {
        return recordExecution(xecWorkloadKey(key), metalExecution,
                               executedInstructions, readyContexts,
                               metalProgramResident);
    }
    [[nodiscard]] std::optional<XECBlockTelemetry> snapshot(XECBlockKey key) const;
    [[nodiscard]] size_t blockCount() const { return workloadCount(); }

private:
    mutable std::shared_mutex mutex_;
    std::unordered_map<XECWorkloadKey, XECWorkloadTelemetry, XECWorkloadKeyHash> workloads_;
};

}  // namespace mosaic::exec
