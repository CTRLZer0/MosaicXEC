/*
 * MosaicXEC — portable CPU execution-shape vocabulary
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: data-only description of bounded CPU throughput topologies. These
 * values describe already-compiled host paths; they never represent generated
 * executable code or a persisted scheduling decision.
 */
#pragma once

#include <cstdint>

namespace mosaic::exec {

/// Static eight-context host topology used by canonical CPU batches.
/// Vector4 is the conservative four-NEON-vector baseline. Hybrid modes split
/// the same eight guest contexts between NEON and scalar integer pipelines.
enum class XECCPUX8Topology : uint8_t {
    Vector4 = 0,
    HybridVector3Scalar2,
    HybridVector2Scalar4,
};

[[nodiscard]] constexpr bool xecValidCPUX8Topology(
    XECCPUX8Topology topology) noexcept {
    switch (topology) {
        case XECCPUX8Topology::Vector4:
        case XECCPUX8Topology::HybridVector3Scalar2:
        case XECCPUX8Topology::HybridVector2Scalar4:
            return true;
    }
    return false;
}

/// CPU throughput shape selected above one x8 batch. `macroWidth` is the total
/// number of simultaneous x8 execution domains, including the caller-inline
/// lane. It is deliberately independent from device identity and workload
/// policy so measured evidence can choose the same shape on any compatible CPU.
struct XECCPUExecutionShape {
    XECCPUX8Topology topology = XECCPUX8Topology::Vector4;
    uint32_t macroWidth = 1;

    [[nodiscard]] constexpr bool valid() const noexcept {
        return xecValidCPUX8Topology(topology) && macroWidth >= 1 && macroWidth <= 4;
    }

    [[nodiscard]] constexpr uint32_t contextCapacity() const noexcept {
        return valid() ? macroWidth * 8U : 0U;
    }

    [[nodiscard]] bool operator==(const XECCPUExecutionShape&) const noexcept = default;
};

struct XECCPUExecutionShapeAvailability {
    bool vector4 = true;
    bool hybridVector3Scalar2 = true;
    bool hybridVector2Scalar4 = true;
    uint32_t maximumMacroWidth = 4;

    [[nodiscard]] constexpr bool allows(XECCPUX8Topology topology) const noexcept {
        switch (topology) {
            case XECCPUX8Topology::Vector4: return vector4;
            case XECCPUX8Topology::HybridVector3Scalar2:
                return hybridVector3Scalar2;
            case XECCPUX8Topology::HybridVector2Scalar4:
                return hybridVector2Scalar4;
        }
        return false;
    }
};

}  // namespace mosaic::exec
