/*
 * MosaicXEC — dataflow wave kernel plan
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: derives execution groups from the existing XIR dataflow analysis so
 * dispatchless and SIMD tiers share one dependency model. The plan is data
 * only; it contains no executable pointers and is never CPU executable memory.
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <mosaic/exec/XECExecutor.h>

namespace mosaic::exec {

struct XECWaveKernelGroup {
    uint32_t operationIndexOffset = 0;
    uint32_t operationCount = 0;
    uint8_t opcode = 0;
    bool simd64x2Eligible = false;
};

struct XECWaveKernelRegion {
    uint32_t groupOffset = 0;
    uint32_t groupCount = 0;
    uint32_t operationCount = 0;
    uint32_t maximumParallelWidth = 0;
    uint32_t simdPairOperationCount = 0;
    bool enabled = false;
};

struct XECWaveKernelPlan {
    uint64_t executionPlanIdentity = 0;
    std::vector<XECWaveKernelRegion> regions;
    std::vector<XECWaveKernelGroup> groups;
    /// Absolute indexes into XECCompiledProgram::fastOperations.
    std::vector<uint32_t> operationIndices;
    uint64_t groupedOperations = 0;
    uint64_t simdPairOperations = 0;
    uint32_t maximumParallelWidth = 0;

    [[nodiscard]] bool empty() const noexcept { return regions.empty(); }
};

/// Builds wave-ordered homogeneous opcode groups from optimized fast operations.
/// Dependencies are delegated to buildRegisterDataflowPlan(); this module never
/// maintains a second liveness/dependency implementation.
[[nodiscard]] bool buildXECWaveKernelPlan(const XECCompiledProgram& program,
                                          XECWaveKernelPlan& output,
                                          std::string& diagnostic);

}  // namespace mosaic::exec
