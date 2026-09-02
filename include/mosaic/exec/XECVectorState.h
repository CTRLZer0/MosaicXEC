/*
 * MosaicXEC — portable persistent two-context vector state
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: architecture-neutral structure-of-arrays state for keeping two
 * homogeneous execution contexts lane-packed across multiple XEC regions.
 * Host vector types never appear in the public ABI.
 */
#pragma once

#include <cstdint>
#include <type_traits>

#include <mosaic/exec/XIR.h>

namespace mosaic::exec {

inline constexpr uint32_t kXECVectorStateLanes2 = 2;

struct alignas(16) XECVectorMachineState2 {
    /// Register-major SoA layout: registers[r][lane]. Every register pair is
    /// naturally 16-byte aligned for one 128-bit host-vector load/store.
    alignas(16) uint64_t registers[32][kXECVectorStateLanes2] = {};
    uint64_t programCounter[kXECVectorStateLanes2] = {};
    uint64_t steps[kXECVectorStateLanes2] = {};
    uint32_t predicate[kXECVectorStateLanes2] = {};
    uint32_t status[kXECVectorStateLanes2] = {
        static_cast<uint32_t>(XECStatus::Running),
        static_cast<uint32_t>(XECStatus::Running),
    };

    [[nodiscard]] bool lockstep() const noexcept {
        return programCounter[0] == programCounter[1] &&
               status[0] == status[1];
    }
};

static_assert(std::is_trivially_copyable_v<XECVectorMachineState2>);
static_assert(std::is_standard_layout_v<XECVectorMachineState2>);
static_assert(alignof(XECVectorMachineState2) >= 16);

/// Control-plane conversion helpers. These are intentionally separate from the
/// hot executor so a scheduler can pack once and keep contexts vector-resident
/// for many regions/traces.
void packXECVectorState2(const XECMachineState& first,
                         const XECMachineState& second,
                         XECVectorMachineState2& output) noexcept;

void unpackXECVectorState2(const XECVectorMachineState2& source,
                           XECMachineState& first,
                           XECMachineState& second) noexcept;

}  // namespace mosaic::exec
