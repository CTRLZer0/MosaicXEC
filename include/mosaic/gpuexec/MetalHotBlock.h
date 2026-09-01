/*
 * MosaicXEC — Metal XEC hot-block compilation
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include <mosaic/exec/XIR.h>

namespace mosaic::gpuexec {

enum class MetalHotBlockError : uint8_t {
    None = 0,
    InvalidXIR,
    ContainsBranch,
    InvalidHaltPlacement,
    BlockTooLarge,
    SourceGenerationFailed,
    DataflowUnavailable,
};

struct MetalHotBlockSource {
    uint64_t contentHash = 0;
    std::string functionName;
    std::string source;
    size_t instructionCount = 0;
    bool readsMemory = false;
    bool writesMemory = false;
    bool halts = false;
    bool dataflowParallel = false;
    uint32_t threadgroupWidth = 1;
};

struct MetalHotBlockBuildResult {
    MetalHotBlockError error = MetalHotBlockError::None;
    MetalHotBlockSource block;
    std::string diagnostic;
    [[nodiscard]] bool succeeded() const noexcept { return error == MetalHotBlockError::None; }
};

[[nodiscard]] MetalHotBlockBuildResult buildMetalHotBlockSource(
    std::span<const exec::XIRInstruction> program);
[[nodiscard]] MetalHotBlockBuildResult buildMetalRegisterDataflowSource(
    std::span<const exec::XIRInstruction> program);

}  // namespace mosaic::gpuexec
