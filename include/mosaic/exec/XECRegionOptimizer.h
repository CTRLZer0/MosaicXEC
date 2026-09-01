/*
 * MosaicXEC — CPU region optimizer
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: post-compile optimizer for predecoded CPU regions. Reuses XIR
 * liveness rather than introducing a second dataflow implementation.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include <mosaic/exec/XECExecutor.h>

namespace mosaic::exec {

struct XECRegionOptimizationStats {
    size_t optimizedRegions = 0;
    size_t originalOperations = 0;
    size_t optimizedOperations = 0;
    uint64_t deadInstructionsElided = 0;
    uint64_t constantInstructionsFolded = 0;
};

/// Refines dynamic pure regions produced by XECCompiler.
///
/// Safety contract:
/// - all architectural registers are considered live at each region boundary;
/// - only overwritten pure writes and Nops may disappear;
/// - partial instruction budgets still execute through the scalar fallback;
/// - no executable memory or host code is generated.
///
/// The pass is deterministic and idempotent because it rebuilds optimized
/// operations from the canonical XIR stored in XECCompiledProgram.
[[nodiscard]] bool optimizeXECCompiledRegions(
    XECCompiledProgram& program,
    XECRegionOptimizationStats& stats,
    std::string& diagnostic);

}  // namespace mosaic::exec
