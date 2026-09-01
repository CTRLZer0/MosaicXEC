/*
 * MosaicXEC — canonical AOT-kernel planning
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: alpha-renames concrete XIR registers into compact deterministic slots
 * so structurally identical regions share one stable AOT-kernel identity.
 * Plans contain data only; no host function or executable pointers are stored.
 */
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <mosaic/exec/XECExecutor.h>

namespace mosaic::exec {

inline constexpr uint8_t kXECInvalidCanonicalSlot = 0xffU;

struct XECCanonicalKernelRegion {
    uint32_t operationOffset = 0;
    uint32_t operationCount = 0;
    uint32_t liveInSlotMask = 0;
    uint32_t liveOutSlotMask = 0;
    uint32_t writtenSlotMask = 0;
    uint64_t structuralHash = 0;
    uint8_t slotCount = 0;
    std::array<uint8_t, 32> slotToRegister{};
    bool enabled = false;
};

struct XECCanonicalKernelPlan {
    uint64_t executionPlanIdentity = 0;
    std::vector<XECCanonicalKernelRegion> regions;
    /// Same compact representation as normal fast operations, except register
    /// operands index canonical slots rather than architectural XIR registers.
    std::vector<XECFastOperation> canonicalOperations;

    [[nodiscard]] bool empty() const noexcept { return regions.empty(); }
};

/// Deterministically canonicalizes all optimized pure regions. Register slots
/// are assigned by semantic first use (sources before destination), independent
/// of the concrete XIR register numbers. MoveImmediate values remain operand
/// data and are intentionally excluded from the structural kernel hash.
[[nodiscard]] bool buildXECCanonicalKernelPlan(
    const XECCompiledProgram& program,
    XECCanonicalKernelPlan& output,
    std::string& diagnostic);

}  // namespace mosaic::exec
