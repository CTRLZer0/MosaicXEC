/*
 * MosaicXEC — static AOT execution stencils
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: finite catalog of precompiled ALU handler derivatives. Runtime plans
 * select stencil IDs and operand data only; host machine code is never emitted,
 * patched or made executable at runtime.
 */
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <mosaic/exec/XECExecutor.h>

namespace mosaic::exec {

class XECRegionResultCache;

inline constexpr uint8_t kXECStaticStencilWidth = 3;
inline constexpr uint16_t kXECStaticStencilCatalogSize = 512; // 8^3

struct XECStaticStencilChunk {
    uint32_t operationOffset = 0;
    uint16_t stencilId = 0;
    uint8_t operationCount = 0;
};

struct XECStaticStencilRegion {
    uint32_t chunkOffset = 0;
    uint32_t chunkCount = 0;
    bool enabled = false;
};

struct XECStaticStencilPlan {
    uint64_t executionPlanIdentity = 0;
    std::vector<XECStaticStencilRegion> regions;
    std::vector<XECStaticStencilChunk> chunks;
    uint64_t coveredXIRInstructions = 0;
    uint64_t coveredFastOperations = 0;

    [[nodiscard]] bool empty() const noexcept { return chunks.empty(); }
};

/// Builds a process-local data plan over an immutable XECCompiledProgram.
/// Only pure regions whose optimized fast operations are all binary ALU ops are
/// stencilized. Other regions keep using the baseline executor.
[[nodiscard]] bool buildXECStaticStencilPlan(
    const XECCompiledProgram& program,
    XECStaticStencilPlan& plan,
    std::string& diagnostic);

class XECStaticStencilExecutor {
public:
    /// Executes stencil-covered full regions and falls back to XECCPUExecutor for
    /// everything else. An optional per-context result cache is probed before a
    /// stencil region and populated after a miss.
    [[nodiscard]] XECExecutionResult execute(
        const XECCompiledProgram& program,
        const XECStaticStencilPlan& stencils,
        std::span<std::byte> memory,
        XECMachineState& state,
        uint64_t instructionBudget,
        XECRegionResultCache* resultCache = nullptr) const;
};

}  // namespace mosaic::exec
