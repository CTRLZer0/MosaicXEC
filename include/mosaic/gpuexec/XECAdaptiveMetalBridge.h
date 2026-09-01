/*
 * MosaicXEC — adaptive Metal scheduler bridge
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include <mosaic/exec/XECAdaptiveScheduler.h>
#include <mosaic/gpuexec/GPUExecutionEngine.h>

namespace mosaic::gpuexec {

struct XECMetalVariantState {
    bool hotEligible = true;
    bool dataflowEligible = true;
    bool stitchedEligible = true;
    HotBlockSnapshot hot{};
    HotBlockSnapshot dataflow{};
    HotBlockSnapshot stitched{};
};

enum class XECMetalRouteState : uint8_t { CPUReady = 0, PrepareMetal, AwaitMetal, MetalReady };

struct XECMetalRoute {
    exec::XECAdaptiveDecision decision{};
    XECMetalRouteState state = XECMetalRouteState::CPUReady;
    HotBlockHandle handle = 0;
};

[[nodiscard]] exec::XECVariantAvailability xecMetalVariantAvailability(
    const Capabilities& capabilities,
    const XECMetalVariantState& state) noexcept;

[[nodiscard]] std::optional<XECMetalRoute> xecSelectMetalRoute(
    const exec::XECAdaptiveScheduler& scheduler,
    exec::XECWorkloadKey workload,
    size_t contextCount,
    uint64_t expectedRemainingExecutions,
    const Capabilities& capabilities,
    const XECMetalVariantState& state);

[[nodiscard]] bool xecPrepareMetalRoute(
    GPUExecutionSession& session,
    const XECMetalRoute& route,
    std::span<const MicroOp> program,
    HotBlockHandle& handle,
    std::string& diagnostic);

[[nodiscard]] bool xecSubmitMetalRoute(
    GPUExecutionSession& session,
    const XECMetalRoute& route,
    std::span<const uint32_t> contextIndices,
    SubmissionTicket& ticket,
    std::string& diagnostic);

[[nodiscard]] bool xecRecordMetalSubmission(
    exec::XECAdaptiveScheduler& scheduler,
    exec::XECWorkloadKey workload,
    exec::XECBackendVariant variant,
    exec::XECSubmissionBackend submissionBackend,
    const SubmissionMetrics& metrics,
    uint64_t executedInstructions,
    size_t readyContexts,
    bool resident);

[[nodiscard]] bool xecRecordCompletedMetalSubmission(
    exec::XECAdaptiveScheduler& scheduler,
    exec::XECWorkloadKey workload,
    exec::XECBackendVariant variant,
    exec::XECSubmissionBackend submissionBackend,
    const GPUExecutionSession& session,
    SubmissionTicket ticket,
    uint64_t executedInstructions,
    size_t readyContexts,
    bool resident);

inline std::optional<XECMetalRoute> xecSelectMetalRoute(
    const exec::XECAdaptiveScheduler& scheduler,
    exec::XECBlockKey block,
    size_t contextCount,
    uint64_t expectedRemainingExecutions,
    const Capabilities& capabilities,
    const XECMetalVariantState& state) {
    return xecSelectMetalRoute(scheduler, exec::xecWorkloadKey(block), contextCount,
                               expectedRemainingExecutions, capabilities, state);
}

}  // namespace mosaic::gpuexec
