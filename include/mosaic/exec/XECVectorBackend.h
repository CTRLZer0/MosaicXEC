/*
 * MosaicXEC — portable CPU vector backend capability
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: compile-time host vector capability exposed to XEC planners without
 * leaking architecture-specific vector types into the public execution ABI.
 */
#pragma once

#include <cstdint>

namespace mosaic::exec {

enum class XECVectorBackend : uint8_t {
    Scalar = 0,
    NEON128,
};

struct XECVectorCapabilities {
    XECVectorBackend backend = XECVectorBackend::Scalar;
    uint16_t vectorBits = 0;
    uint8_t lanes64 = 1;

    [[nodiscard]] bool available() const noexcept {
        return backend != XECVectorBackend::Scalar;
    }
};

[[nodiscard]] constexpr XECVectorCapabilities xecVectorCapabilities() noexcept {
#if defined(__aarch64__) && defined(__ARM_NEON)
    return {
        .backend = XECVectorBackend::NEON128,
        .vectorBits = 128,
        .lanes64 = 2,
    };
#else
    return {};
#endif
}

}  // namespace mosaic::exec
