/*
 * MosaicXEC — portable persistent multi-context vector state
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: guest-neutral SoA state for batching up to eight homogeneous execution
 * contexts across multiple 128-bit host vectors. Host vector types never appear
 * in the public ABI.
 */
#pragma once

#include <cstdint>
#include <span>
#include <type_traits>

#include <mosaic/exec/XIR.h>

namespace mosaic::exec {

inline constexpr uint32_t kXECVectorBatchMaxContexts = 8;
inline constexpr uint32_t kXECVectorBatchMaxVectors64x2 =
    kXECVectorBatchMaxContexts / 2;

struct alignas(16) XECVectorBatchState {
    /// Register-major SoA layout. Every adjacent context pair begins at a
    /// 16-byte-aligned address and maps naturally to one uint64x2 host vector.
    alignas(16) uint64_t registers[32][kXECVectorBatchMaxContexts] = {};
    uint64_t programCounter[kXECVectorBatchMaxContexts] = {};
    uint64_t steps[kXECVectorBatchMaxContexts] = {};
    uint32_t predicate[kXECVectorBatchMaxContexts] = {};
    uint32_t status[kXECVectorBatchMaxContexts] = {};
    uint32_t contextCount = 0;

    [[nodiscard]] bool validContextCount() const noexcept {
        return contextCount >= 2 && contextCount <= kXECVectorBatchMaxContexts &&
               (contextCount & 1U) == 0;
    }

    [[nodiscard]] bool lockstep() const noexcept {
        if (!validContextCount())
            return false;
        const uint64_t pc = programCounter[0];
        const uint32_t currentStatus = status[0];
        for (uint32_t lane = 1; lane < contextCount; ++lane) {
            if (programCounter[lane] != pc || status[lane] != currentStatus)
                return false;
        }
        return true;
    }
};

static_assert(std::is_trivially_copyable_v<XECVectorBatchState>);
static_assert(std::is_standard_layout_v<XECVectorBatchState>);
static_assert(alignof(XECVectorBatchState) >= 16);

/// Control-plane helpers. Packing is intentionally outside the hot executor so
/// schedulers can keep contexts in SoA form across many prepared regions.
[[nodiscard]] bool packXECVectorBatchState(
    std::span<const XECMachineState> source,
    XECVectorBatchState& output) noexcept;

[[nodiscard]] bool unpackXECVectorBatchState(
    const XECVectorBatchState& source,
    std::span<XECMachineState> output) noexcept;

}  // namespace mosaic::exec
