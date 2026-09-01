/*
 * MosaicXEC — checked arithmetic primitives
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: allocation-free unsigned arithmetic helpers used by execution
 * metadata and bounded runtime structures. Kept inside MosaicXEC so the
 * standalone package has no dependency on Mosaic core.
 */
#pragma once

#include <limits>
#include <type_traits>

namespace mosaic::exec {

template <typename T>
[[nodiscard]] constexpr bool xecCheckedAdd(T lhs, T rhs, T& result) noexcept {
    static_assert(std::is_integral_v<T> && std::is_unsigned_v<T>);
    const T maximum = std::numeric_limits<T>::max();
    if (lhs > maximum - rhs) return false;
    result = static_cast<T>(lhs + rhs);
    return true;
}

template <typename T>
[[nodiscard]] constexpr bool xecCheckedMultiply(T lhs, T rhs, T& result) noexcept {
    static_assert(std::is_integral_v<T> && std::is_unsigned_v<T>);
    if (lhs == 0 || rhs == 0) {
        result = 0;
        return true;
    }
    const T maximum = std::numeric_limits<T>::max();
    if (lhs > maximum / rhs) return false;
    result = static_cast<T>(lhs * rhs);
    return true;
}

template <typename T>
[[nodiscard]] constexpr T xecSaturatingAdd(T lhs, T rhs) noexcept {
    static_assert(std::is_integral_v<T> && std::is_unsigned_v<T>);
    const T maximum = std::numeric_limits<T>::max();
    return rhs > maximum - lhs ? maximum : static_cast<T>(lhs + rhs);
}

}  // namespace mosaic::exec
