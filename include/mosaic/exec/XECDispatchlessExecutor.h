/*
 * MosaicXEC — dispatchless wave CPU execution tier
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: executes homogeneous dataflow groups through statically compiled
 * opcode-specialized loops. Opcode selection occurs once per group instead of
 * once per XIR; uncovered regions fall back to replicated execution.
 */
#pragma once

#include <cstdint>
#include <span>

#include <mosaic/exec/XECWaveKernelPlan.h>

namespace mosaic::exec {

class XECDispatchlessCPUExecutor {
public:
    [[nodiscard]] XECExecutionResult execute(
        const XECCompiledProgram& program,
        const XECWaveKernelPlan& plan,
        std::span<std::byte> memory,
        XECMachineState& state,
        uint64_t instructionBudget) const;
};

}  // namespace mosaic::exec
