/*
 * MosaicXEC — replicated-dispatch CPU execution tier
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: portable build-time dispatch replication for optimized pure regions.
 * Multiple static switch sites reduce branch-target interference without GNU
 * computed-goto extensions or runtime-generated executable memory.
 */
#pragma once

#include <cstdint>
#include <span>

#include <mosaic/exec/XECExecutor.h>

namespace mosaic::exec {

class XECRegionResultCache;

inline constexpr uint8_t kXECReplicatedDispatchWidth = 8;

class XECReplicatedCPUExecutor {
public:
    /// Executes complete optimized pure regions through eight replicated static
    /// dispatch sites. Unsupported paths and partial budgets use the baseline
    /// executor. Optional result memoization is checked before replicated work.
    [[nodiscard]] XECExecutionResult execute(
        const XECCompiledProgram& program,
        std::span<std::byte> memory,
        XECMachineState& state,
        uint64_t instructionBudget,
        XECRegionResultCache* resultCache = nullptr) const;
};

}  // namespace mosaic::exec
