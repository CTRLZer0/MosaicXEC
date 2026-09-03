/*
 * MosaicXEC — checked scalar floating-point correctness helpers
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECScalarFP.h>

#include <bit>
#include <cfenv>
#include <cstdint>
#include <limits>

#pragma STDC FENV_ACCESS ON

namespace mosaic::exec {
namespace {

constexpr std::uint32_t kSign32 = 0x80000000U;
constexpr std::uint32_t kExponent32 = 0x7F800000U;
constexpr std::uint32_t kMantissa32 = 0x007FFFFFU;
constexpr std::uint32_t kQuietNaN32 = 0x00400000U;

[[nodiscard]] constexpr bool isInfinity32(std::uint32_t bits) noexcept {
    return (bits & ~kSign32) == kExponent32;
}

[[nodiscard]] constexpr std::uint32_t quietNaN32(std::uint32_t bits) noexcept {
    return bits | kQuietNaN32;
}

[[nodiscard]] constexpr std::uint32_t mapHostExceptions(int raised) noexcept {
    std::uint32_t exceptions = 0;
    if ((raised & FE_INVALID) != 0)
        exceptions |= static_cast<std::uint32_t>(XECFPException::Invalid);
    if ((raised & FE_DIVBYZERO) != 0)
        exceptions |= static_cast<std::uint32_t>(XECFPException::DivideByZero);
    if ((raised & FE_OVERFLOW) != 0)
        exceptions |= static_cast<std::uint32_t>(XECFPException::Overflow);
    if ((raised & FE_UNDERFLOW) != 0)
        exceptions |= static_cast<std::uint32_t>(XECFPException::Underflow);
    if ((raised & FE_INEXACT) != 0)
        exceptions |= static_cast<std::uint32_t>(XECFPException::Inexact);
    return exceptions;
}

}  // namespace

XECCheckedFP32Result XECScalarFP::add32Checked(std::uint32_t lhs,
                                               std::uint32_t rhs) noexcept {
    static_assert(sizeof(float) == sizeof(std::uint32_t));
    static_assert(std::numeric_limits<float>::is_iec559,
                  "checked MosaicXEC FP32 requires IEC 60559/IEEE-754 float");

    // IEEE/ARM-style payload-preserving NaN selection for the non-default-NaN
    // profile: signalling NaNs take priority and are quieted while raising
    // Invalid; otherwise the first quiet NaN is propagated unchanged.
    if (isSignalingNaN32(lhs)) {
        return {
            .bits = quietNaN32(lhs),
            .exceptions = static_cast<std::uint32_t>(XECFPException::Invalid),
            .valid = true,
        };
    }
    if (isSignalingNaN32(rhs)) {
        return {
            .bits = quietNaN32(rhs),
            .exceptions = static_cast<std::uint32_t>(XECFPException::Invalid),
            .valid = true,
        };
    }
    if (isNaN32(lhs))
        return {.bits = lhs, .exceptions = 0, .valid = true};
    if (isNaN32(rhs))
        return {.bits = rhs, .exceptions = 0, .valid = true};

    // +inf + -inf (or vice versa) is the one invalid finite-arithmetic shape
    // for addition. A generated invalid result has the architecture-neutral
    // canonical quiet NaN while preserving the Invalid sticky indication.
    if (isInfinity32(lhs) && isInfinity32(rhs) &&
        ((lhs ^ rhs) & kSign32) != 0U) {
        return {
            .bits = kCanonicalNaN32,
            .exceptions = static_cast<std::uint32_t>(XECFPException::Invalid),
            .valid = true,
        };
    }

    // Isolate the caller's thread-local floating environment. The checked XIR
    // profile is explicitly RN/ties-even with traps masked. Volatile operands
    // force a real host FP operation so hardware sticky flags are observable.
    std::fenv_t saved{};
    if (std::feholdexcept(&saved) != 0)
        return {};
    if (std::fesetround(FE_TONEAREST) != 0) {
        (void)std::fesetenv(&saved);
        return {};
    }

    volatile float a = std::bit_cast<float>(lhs);
    volatile float b = std::bit_cast<float>(rhs);
    volatile float result = a + b;
    const int raised = std::fetestexcept(
        FE_INVALID | FE_DIVBYZERO | FE_OVERFLOW | FE_UNDERFLOW | FE_INEXACT);
    const std::uint32_t resultBits = std::bit_cast<std::uint32_t>(
        static_cast<float>(result));
    const bool restored = std::fesetenv(&saved) == 0;
    if (!restored)
        return {};

    return {
        .bits = resultBits,
        .exceptions = mapHostExceptions(raised),
        .valid = true,
    };
}

}  // namespace mosaic::exec
