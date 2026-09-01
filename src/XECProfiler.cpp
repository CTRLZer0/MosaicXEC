/*
 * MosaicXEC — execution workload profiler
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECProfiler.h>

#include <mosaic/exec/XECCheckedArithmetic.h>

#include <algorithm>
#include <mutex>

namespace mosaic::exec {

bool XECProfiler::registerWorkload(
    XECWorkloadKey key,
    std::span<const XIRInstruction> program) {
    if (program.empty()) return false;
    XECWorkloadTelemetry telemetry;
    telemetry.key = key;
    telemetry.profile = analyzeXIR(program);
    std::unique_lock lock(mutex_);
    return workloads_.emplace(key, std::move(telemetry)).second;
}

bool XECProfiler::eraseWorkload(XECWorkloadKey key) {
    std::unique_lock lock(mutex_);
    return workloads_.erase(key) != 0;
}

void XECProfiler::clear() {
    std::unique_lock lock(mutex_);
    workloads_.clear();
}

bool XECProfiler::recordExecution(
    XECWorkloadKey key,
    bool metalExecution,
    uint64_t executedInstructions,
    size_t readyContexts,
    bool metalProgramResident) {
    std::unique_lock lock(mutex_);
    const auto found = workloads_.find(key);
    if (found == workloads_.end()) return false;

    auto& telemetry = found->second;
    telemetry.executionCount = xecSaturatingAdd<uint64_t>(telemetry.executionCount, 1);
    telemetry.executedInstructions = xecSaturatingAdd<uint64_t>(
        telemetry.executedInstructions, executedInstructions);
    telemetry.maximumReadyContexts =
        std::max(telemetry.maximumReadyContexts, readyContexts);
    telemetry.metalProgramResident = metalProgramResident;
    if (metalExecution)
        telemetry.metalExecutions =
            xecSaturatingAdd<uint64_t>(telemetry.metalExecutions, 1);
    else
        telemetry.cpuExecutions =
            xecSaturatingAdd<uint64_t>(telemetry.cpuExecutions, 1);
    return true;
}

std::optional<XECWorkloadTelemetry> XECProfiler::snapshot(
    XECWorkloadKey key) const {
    std::shared_lock lock(mutex_);
    const auto found = workloads_.find(key);
    if (found == workloads_.end()) return std::nullopt;
    return found->second;
}

std::optional<XECProfilerEvidence> XECProfiler::snapshotEvidence(
    XECWorkloadKey key) const {
    std::shared_lock lock(mutex_);
    const auto found = workloads_.find(key);
    if (found == workloads_.end()) return std::nullopt;
    const auto& telemetry = found->second;
    return XECProfilerEvidence{
        .executionCount = telemetry.executionCount,
        .executedInstructions = telemetry.executedInstructions,
        .cpuExecutions = telemetry.cpuExecutions,
        .metalExecutions = telemetry.metalExecutions,
        .maximumReadyContexts = telemetry.maximumReadyContexts,
    };
}

bool XECProfiler::restoreEvidence(
    XECWorkloadKey key,
    const XECProfilerEvidence& evidence) {
    std::unique_lock lock(mutex_);
    const auto found = workloads_.find(key);
    if (found == workloads_.end()) return false;

    auto& telemetry = found->second;
    telemetry.executionCount = xecSaturatingAdd<uint64_t>(
        telemetry.executionCount, evidence.executionCount);
    telemetry.executedInstructions = xecSaturatingAdd<uint64_t>(
        telemetry.executedInstructions, evidence.executedInstructions);
    telemetry.cpuExecutions = xecSaturatingAdd<uint64_t>(
        telemetry.cpuExecutions, evidence.cpuExecutions);
    telemetry.metalExecutions = xecSaturatingAdd<uint64_t>(
        telemetry.metalExecutions, evidence.metalExecutions);
    telemetry.maximumReadyContexts = std::max(
        telemetry.maximumReadyContexts, evidence.maximumReadyContexts);
    return true;
}

std::optional<XECBlockTelemetry> XECProfiler::snapshot(XECBlockKey key) const {
    const auto workload = snapshot(xecWorkloadKey(key));
    if (!workload.has_value()) return std::nullopt;
    return XECBlockTelemetry{
        .key = key,
        .profile = workload->profile,
        .executionCount = workload->executionCount,
        .executedInstructions = workload->executedInstructions,
        .cpuExecutions = workload->cpuExecutions,
        .metalExecutions = workload->metalExecutions,
        .maximumReadyContexts = workload->maximumReadyContexts,
        .metalProgramResident = workload->metalProgramResident,
    };
}

size_t XECProfiler::workloadCount() const {
    std::shared_lock lock(mutex_);
    return workloads_.size();
}

}  // namespace mosaic::exec
