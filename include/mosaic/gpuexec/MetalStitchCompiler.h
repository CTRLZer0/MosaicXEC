/*
 * MosaicXEC — Metal XEC function-stitching compiler
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include <mosaic/exec/XIR.h>

namespace mosaic::gpuexec {

using MetalStitchedHandle = uint64_t;

enum class MetalStitchedState : uint8_t { Missing = 0, Compiling, Ready, Failed };

struct MetalStitchedSnapshot {
    MetalStitchedHandle handle = 0;
    MetalStitchedState state = MetalStitchedState::Missing;
    uint64_t shapeHash = 0;
    size_t instructionCount = 0;
    bool readsMemory = false;
    bool writesMemory = false;
    bool writesPredicate = false;
    std::string diagnostic;
};

class MetalStitchCompiler {
public:
    virtual ~MetalStitchCompiler() = default;
    [[nodiscard]] virtual bool prepare(std::span<const exec::XIRInstruction> program,
                                       MetalStitchedHandle& handle,
                                       std::string& diagnostic) = 0;
    [[nodiscard]] virtual MetalStitchedSnapshot snapshot(MetalStitchedHandle handle) const = 0;
    [[nodiscard]] virtual void* nativePipeline(MetalStitchedHandle handle) const noexcept = 0;
    [[nodiscard]] virtual bool release(MetalStitchedHandle handle) noexcept {
        (void)handle; return false;
    }
};

[[nodiscard]] std::unique_ptr<MetalStitchCompiler> createMetalStitchCompiler(
    size_t maximumResidentShapes,
    std::string& diagnostic);

}  // namespace mosaic::gpuexec
