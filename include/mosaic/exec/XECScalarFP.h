/*
 * MosaicXEC — guest-neutral scalar floating-point semantics
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once

#include <bit>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <limits>

namespace mosaic::exec {

enum class XECFPException : std::uint32_t {
    Invalid = 1U << 0U,
    DivideByZero = 1U << 1U,
    Overflow = 1U << 2U,
    Underflow = 1U << 3U,
    Inexact = 1U << 4U,
    InputDenormal = 1U << 5U,
};

enum class XECCheckedFP32Operation : std::uint8_t {
    Add = 0,
    Subtract,
    Multiply,
    Divide,
};

struct XECCheckedFP32Result {
    std::uint32_t bits = 0;
    std::uint32_t exceptions = 0;
    bool valid = false;
};

/// Scalar-FP execution profiles used by XIR.
///
/// The original FP*32/FP*64 operations are a deliberately simple canonical-NaN
/// profile. The checked binary32 operations are the correctness profile used by
/// guest frontends that also own architectural sticky exception state: IEEE
/// binary32, round-to-nearest/ties-to-even, gradual underflow, payload-preserving
/// NaNs and explicit exception reporting. Guest control words remain outside XEC.
struct XECScalarFP {
    static constexpr std::uint32_t kCanonicalNaN32 = 0x7FC00000U;
    static constexpr std::uint64_t kCanonicalNaN64 = 0x7FF8000000000000ULL;

    [[nodiscard]] static constexpr bool isNaN32(std::uint32_t bits) noexcept {
        return (bits & 0x7F800000U) == 0x7F800000U &&
               (bits & 0x007FFFFFU) != 0U;
    }

    [[nodiscard]] static constexpr bool isSignalingNaN32(std::uint32_t bits) noexcept {
        return isNaN32(bits) && (bits & 0x00400000U) == 0U;
    }

    [[nodiscard]] static constexpr bool isNaN64(std::uint64_t bits) noexcept {
        return (bits & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL &&
               (bits & 0x000FFFFFFFFFFFFFULL) != 0ULL;
    }

    [[nodiscard]] static constexpr bool isSubnormal32(std::uint32_t bits) noexcept {
        return (bits & 0x7F800000U) == 0U && (bits & 0x007FFFFFU) != 0U;
    }

    [[nodiscard]] static std::uint32_t add32(std::uint32_t lhs,
                                             std::uint32_t rhs) noexcept {
        return binary32(lhs, rhs, [](float a, float b) { return a + b; });
    }
    [[nodiscard]] static std::uint32_t sub32(std::uint32_t lhs,
                                             std::uint32_t rhs) noexcept {
        return binary32(lhs, rhs, [](float a, float b) { return a - b; });
    }
    [[nodiscard]] static std::uint32_t mul32(std::uint32_t lhs,
                                             std::uint32_t rhs) noexcept {
        return binary32(lhs, rhs, [](float a, float b) { return a * b; });
    }
    [[nodiscard]] static std::uint32_t div32(std::uint32_t lhs,
                                             std::uint32_t rhs) noexcept {
        return binary32(lhs, rhs, [](float a, float b) { return a / b; });
    }

    [[nodiscard]] static std::uint64_t add64(std::uint64_t lhs,
                                             std::uint64_t rhs) noexcept {
        return binary64(lhs, rhs, [](double a, double b) { return a + b; });
    }
    [[nodiscard]] static std::uint64_t sub64(std::uint64_t lhs,
                                             std::uint64_t rhs) noexcept {
        return binary64(lhs, rhs, [](double a, double b) { return a - b; });
    }
    [[nodiscard]] static std::uint64_t mul64(std::uint64_t lhs,
                                             std::uint64_t rhs) noexcept {
        return binary64(lhs, rhs, [](double a, double b) { return a * b; });
    }
    [[nodiscard]] static std::uint64_t div64(std::uint64_t lhs,
                                             std::uint64_t rhs) noexcept {
        return binary64(lhs, rhs, [](double a, double b) { return a / b; });
    }

    [[nodiscard]] static XECCheckedFP32Result add32Checked(
        std::uint32_t lhs, std::uint32_t rhs) noexcept {
        return binary32Checked(lhs, rhs, XECCheckedFP32Operation::Add);
    }

    [[nodiscard]] static XECCheckedFP32Result sub32Checked(
        std::uint32_t lhs, std::uint32_t rhs) noexcept {
        return binary32Checked(lhs, rhs, XECCheckedFP32Operation::Subtract);
    }

    [[nodiscard]] static XECCheckedFP32Result mul32Checked(
        std::uint32_t lhs, std::uint32_t rhs) noexcept {
        return binary32Checked(lhs, rhs, XECCheckedFP32Operation::Multiply);
    }

    [[nodiscard]] static XECCheckedFP32Result div32Checked(
        std::uint32_t lhs, std::uint32_t rhs) noexcept {
        return binary32Checked(lhs, rhs, XECCheckedFP32Operation::Divide);
    }

private:
    [[nodiscard]] static constexpr std::uint32_t exceptionBit(
        XECFPException exception) noexcept {
        return static_cast<std::uint32_t>(exception);
    }

    [[nodiscard]] static constexpr std::uint32_t mapHostExceptions(int raised) noexcept {
        std::uint32_t exceptions = 0;
        if ((raised & FE_INVALID) != 0)
            exceptions |= exceptionBit(XECFPException::Invalid);
        if ((raised & FE_DIVBYZERO) != 0)
            exceptions |= exceptionBit(XECFPException::DivideByZero);
        if ((raised & FE_OVERFLOW) != 0)
            exceptions |= exceptionBit(XECFPException::Overflow);
        if ((raised & FE_UNDERFLOW) != 0)
            exceptions |= exceptionBit(XECFPException::Underflow);
        if ((raised & FE_INEXACT) != 0)
            exceptions |= exceptionBit(XECFPException::Inexact);
        return exceptions;
    }

    // Returns valid=false if the host cannot provide an isolated IEEE floating
    // environment. Signalling NaNs are handled before host arithmetic so their
    // payload is preserved deterministically; qNaNs propagate in operand order.
    [[nodiscard]] static XECCheckedFP32Result binary32Checked(
        std::uint32_t lhs,
        std::uint32_t rhs,
        XECCheckedFP32Operation operation) noexcept {
        static_assert(sizeof(float) == sizeof(std::uint32_t));
        static_assert(std::numeric_limits<float>::is_iec559,
                      "checked MosaicXEC FP32 requires IEC 60559/IEEE-754 float");

        if (isSignalingNaN32(lhs)) {
            return {
                .bits = lhs | 0x00400000U,
                .exceptions = exceptionBit(XECFPException::Invalid),
                .valid = true,
            };
        }
        if (isSignalingNaN32(rhs)) {
            return {
                .bits = rhs | 0x00400000U,
                .exceptions = exceptionBit(XECFPException::Invalid),
                .valid = true,
            };
        }
        if (isNaN32(lhs))
            return {.bits = lhs, .exceptions = 0, .valid = true};
        if (isNaN32(rhs))
            return {.bits = rhs, .exceptions = 0, .valid = true};

        std::fenv_t saved{};
        if (std::feholdexcept(&saved) != 0)
            return {};
        if (std::fesetround(FE_TONEAREST) != 0) {
            (void)std::fesetenv(&saved);
            return {};
        }

        volatile float a = std::bit_cast<float>(lhs);
        volatile float b = std::bit_cast<float>(rhs);
        volatile float value = 0.0F;
        switch (operation) {
        case XECCheckedFP32Operation::Add:
            value = a + b;
            break;
        case XECCheckedFP32Operation::Subtract:
            value = a - b;
            break;
        case XECCheckedFP32Operation::Multiply:
            value = a * b;
            break;
        case XECCheckedFP32Operation::Divide:
            value = a / b;
            break;
        }

        const int raised = std::fetestexcept(
            FE_INVALID | FE_DIVBYZERO | FE_OVERFLOW | FE_UNDERFLOW | FE_INEXACT);
        std::uint32_t bits = std::bit_cast<std::uint32_t>(
            static_cast<float>(value));
        if (std::fesetenv(&saved) != 0)
            return {};

        // Invalid arithmetic with non-NaN operands (0*inf, 0/0, inf/inf,
        // inf-inf, ...) has no payload source. Make its result deterministic.
        if (isNaN32(bits))
            bits = kCanonicalNaN32;

        return {
            .bits = bits,
            .exceptions = mapHostExceptions(raised),
            .valid = true,
        };
    }

    template<class Operation>
    [[nodiscard]] static std::uint32_t binary32(std::uint32_t lhs,
                                                std::uint32_t rhs,
                                                Operation operation) noexcept {
        static_assert(sizeof(float) == sizeof(std::uint32_t));
        static_assert(std::numeric_limits<float>::is_iec559,
                      "MosaicXEC scalar FP32 requires IEC 60559/IEEE-754 float");
        if (isNaN32(lhs) || isNaN32(rhs))
            return kCanonicalNaN32;
        const float result = operation(std::bit_cast<float>(lhs),
                                       std::bit_cast<float>(rhs));
        if (std::isnan(result))
            return kCanonicalNaN32;
        return std::bit_cast<std::uint32_t>(result);
    }

    template<class Operation>
    [[nodiscard]] static std::uint64_t binary64(std::uint64_t lhs,
                                                std::uint64_t rhs,
                                                Operation operation) noexcept {
        static_assert(sizeof(double) == sizeof(std::uint64_t));
        static_assert(std::numeric_limits<double>::is_iec559,
                      "MosaicXEC scalar FP64 requires IEC 60559/IEEE-754 double");
        if (isNaN64(lhs) || isNaN64(rhs))
            return kCanonicalNaN64;
        const double result = operation(std::bit_cast<double>(lhs),
                                        std::bit_cast<double>(rhs));
        if (std::isnan(result))
            return kCanonicalNaN64;
        return std::bit_cast<std::uint64_t>(result);
    }
};

}  // namespace mosaic::exec
