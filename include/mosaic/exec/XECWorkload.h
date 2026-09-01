/*
 * MosaicXEC — adaptive workload identity
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: collision-resistant scheduler/profiler identity shared by basic blocks
 * and materialized traces. Keeping workload kind in the key prevents trace cost
 * samples from contaminating the first basic block's telemetry.
 */
#pragma once

#include <cstddef>
#include <cstdint>

#include <mosaic/exec/XECBlock.h>

namespace mosaic::exec {

enum class XECWorkloadKind : uint8_t {
    Block = 0,
    Trace = 1,
};

struct XECWorkloadKey {
    XECWorkloadKind kind = XECWorkloadKind::Block;
    uint64_t identity = 0;
    uint64_t generation = 0;

    [[nodiscard]] bool operator==(const XECWorkloadKey&) const noexcept = default;

    [[nodiscard]] static constexpr XECWorkloadKey block(XECBlockKey key) noexcept {
        return {
            .kind = XECWorkloadKind::Block,
            .identity = key.guestAddress,
            .generation = key.generation,
        };
    }

    /// Trace fingerprints already include every source block address,
    /// generation and XIR content. generation is retained as a caller-owned
    /// epoch for future invalidation domains and defaults to zero.
    [[nodiscard]] static constexpr XECWorkloadKey trace(
        uint64_t fingerprint,
        uint64_t generation = 0) noexcept {
        return {
            .kind = XECWorkloadKind::Trace,
            .identity = fingerprint,
            .generation = generation,
        };
    }
};

struct XECWorkloadKeyHash {
    [[nodiscard]] size_t operator()(const XECWorkloadKey& key) const noexcept {
        uint64_t mixed = key.identity;
        mixed ^= key.generation + 0x9e3779b97f4a7c15ULL +
                 (mixed << 6U) + (mixed >> 2U);
        mixed ^= static_cast<uint64_t>(key.kind) * 0xd6e8feb86659fd93ULL;
        mixed ^= mixed >> 33U;
        mixed *= 0xff51afd7ed558ccdULL;
        mixed ^= mixed >> 33U;
        return static_cast<size_t>(mixed);
    }
};

[[nodiscard]] constexpr XECWorkloadKey xecWorkloadKey(XECBlockKey key) noexcept {
    return XECWorkloadKey::block(key);
}

}  // namespace mosaic::exec
