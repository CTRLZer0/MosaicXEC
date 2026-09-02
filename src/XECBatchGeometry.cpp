/*
 * Mosaic — XEC batch dispatch geometry
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECBatchGeometry.h>

#include <algorithm>
#include <limits>

namespace mosaic::exec {

size_t xecBatchDispatchCapacity(size_t submittedContexts,
                                size_t sessionCapacity) noexcept {
    if (submittedContexts == 0 || sessionCapacity == 0 ||
        submittedContexts > sessionCapacity)
        return 0;
    if (submittedContexts == sessionCapacity)
        return sessionCapacity;

    size_t bucket = 1;
    while (bucket < submittedContexts) {
        if (bucket > std::numeric_limits<size_t>::max() / 2)
            return sessionCapacity;
        bucket *= 2;
    }
    return bucket <= sessionCapacity ? bucket : sessionCapacity;
}

XECCPUVectorBatchGeometry xecCPUVectorBatchGeometry(
    uint32_t readyContexts,
    uint32_t maximumVectorizedContexts) noexcept {
    XECCPUVectorBatchGeometry geometry;
    if (readyContexts == 0 || maximumVectorizedContexts < 2) {
        geometry.scalarTailContexts = readyContexts;
        return geometry;
    }

    const uint32_t boundedMaximum = std::min<uint32_t>(
        maximumVectorizedContexts, 8U);
    const uint32_t available = std::min(readyContexts, boundedMaximum);
    geometry.vectorizedContexts = available & ~uint32_t{1};
    geometry.vectorCount = geometry.vectorizedContexts / 2U;
    geometry.scalarTailContexts = readyContexts - geometry.vectorizedContexts;
    return geometry;
}

}  // namespace mosaic::exec
