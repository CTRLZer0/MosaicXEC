/*
 * Mosaic — XEC batch dispatch geometry
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: backend-neutral selection of reusable batch capacities. Metal uses
 * power-of-two submission buckets; CPU SIMD uses adjacent context pairs and can
 * consume any even width up to the configured bounded maximum.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace mosaic::exec {

[[nodiscard]] size_t xecBatchDispatchCapacity(
    size_t submittedContexts,
    size_t sessionCapacity) noexcept;

struct XECCPUVectorBatchGeometry {
    uint32_t vectorizedContexts = 0;
    uint32_t vectorCount = 0;
    uint32_t scalarTailContexts = 0;

    [[nodiscard]] bool vectorized() const noexcept {
        return vectorizedContexts >= 2 && vectorCount != 0;
    }
};

/// Selects the largest immediately available even batch without waiting for
/// more contexts. This keeps throughput policy separate from future latency
/// policy: a scheduler may decide whether to wait, but geometry never does.
[[nodiscard]] XECCPUVectorBatchGeometry xecCPUVectorBatchGeometry(
    uint32_t readyContexts,
    uint32_t maximumVectorizedContexts = 8) noexcept;

}  // namespace mosaic::exec
