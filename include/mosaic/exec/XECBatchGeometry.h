/*
 * Mosaic — XEC batch dispatch geometry
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: backend-neutral selection of reusable batch dispatch capacities.
 * Metal uses power-of-two buckets so pre-encoded ICBs amortize setup cost
 * without dispatching the entire session capacity for small batches.
 * Changelog:
 * - 2026-09-01: initial bounded power-of-two dispatch bucketing.
 */
#pragma once
#include <cstddef>
namespace mosaic::exec {
[[nodiscard]] size_t xecBatchDispatchCapacity(size_t submittedContexts,size_t sessionCapacity) noexcept;
}  // namespace mosaic::exec
