/*
 * MosaicXEC — SIMD CPU execution tier
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: portable vector execution entry points. Intra-context execution packs
 * proven-independent same-op XIR from dataflow waves. Paired execution maps two
 * homogeneous contexts to 64-bit lanes, using NEON on AArch64 when available.
 */
#pragma once

#include <cstdint>
#include <span>

#include <mosaic/exec/XECVectorBackend.h>
#include <mosaic/exec/XECWaveKernelPlan.h>

namespace mosaic::exec {

struct XECPairedExecutionResult {
    XECExecutionResult first;
    XECExecutionResult second;
    XECVectorBackend backend = XECVectorBackend::Scalar;
    uint64_t vectorizedInstructionsPerContext = 0;

    [[nodiscard]] bool usedVectorBackend() const noexcept {
        return backend != XECVectorBackend::Scalar;
    }
};

class XECSIMDCPUExecutor {
public:
    /// Vectorizes independent 64-bit operations inside one context. A region is
    /// admitted only when the shared wave plan exposes at least one full pair;
    /// otherwise the replicated executor remains the fast fallback.
    [[nodiscard]] XECExecutionResult execute(
        const XECCompiledProgram& program,
        const XECWaveKernelPlan& plan,
        std::span<std::byte> memory,
        XECMachineState& state,
        uint64_t instructionBudget) const;

    /// Executes two homogeneous contexts as the two uint64 lanes of a 128-bit
    /// host vector. This path is especially useful for serial guest dependency
    /// chains where intra-context SIMD has no legal parallel wave.
    [[nodiscard]] XECPairedExecutionResult executePair(
        const XECCompiledProgram& program,
        std::span<std::byte> memory,
        XECMachineState& first,
        XECMachineState& second,
        uint64_t instructionBudget) const;
};

}  // namespace mosaic::exec
