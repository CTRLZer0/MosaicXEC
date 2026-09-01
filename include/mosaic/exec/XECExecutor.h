/*
 * Mosaic — XEC CPU execution tier
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: validates and executes XIR with statically compiled CPU primitives
 * and bounded superinstructions. No runtime CPU machine code is generated.
 * Changelog:
 * - 2026-09-01: generalize CPU superinstructions into bounded ALU/memory/branch families.
 * - 2026-08-31: initial CPU XEC compiler and executor.
 */
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <mosaic/exec/XIR.h>

namespace mosaic::exec {

enum class XECDispatchKind : uint8_t {
    Scalar = 0,
    MovePairBinary,
    LoadBinaryStore,
    CompareBranch,
};

struct XECCompiledProgram {
    std::vector<XIRInstruction> instructions;
    std::vector<XECDispatchKind> dispatchByPC;
    uint32_t superinstructionCount = 0;

    [[nodiscard]] bool empty() const noexcept { return instructions.empty(); }
};

class XECCompiler {
public:
    [[nodiscard]] static bool compile(std::span<const XIRInstruction> source,
                                      XECCompiledProgram& output,
                                      std::string& diagnostic);
};

class XECCPUExecutor {
public:
    [[nodiscard]] XECExecutionResult execute(const XECCompiledProgram& program,
                                             std::span<std::byte> memory,
                                             XECMachineState& state,
                                             uint64_t instructionBudget) const;
};

}  // namespace mosaic::exec
