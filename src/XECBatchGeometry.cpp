/*
 * Mosaic — XEC batch dispatch geometry
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECBatchGeometry.h>
#include <limits>
namespace mosaic::exec {
size_t xecBatchDispatchCapacity(size_t submittedContexts,size_t sessionCapacity) noexcept {
    if(submittedContexts==0||sessionCapacity==0||submittedContexts>sessionCapacity)return 0;
    if(submittedContexts==sessionCapacity)return sessionCapacity;
    size_t bucket=1;while(bucket<submittedContexts){if(bucket>std::numeric_limits<size_t>::max()/2)return sessionCapacity;bucket*=2;}
    return bucket<=sessionCapacity?bucket:sessionCapacity;
}
} // namespace mosaic::exec
