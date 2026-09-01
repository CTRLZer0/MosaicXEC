/*
 * MosaicXEC — checked integer arithmetic primitives
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: allocation-free overflow, bounds and saturating helpers used by the
 * standalone execution engine. Header-only by design so embedding MosaicXEC
 * never creates a second runtime utility dependency.
 */
#pragma once

#include <limits>
#include <type_traits>

namespace mosaic::core {

template <typename Offset, typename Size, typename Limit>
[[nodiscard]] constexpr bool rangeFits(Offset offset, Size size, Limit limit) noexcept {
    static_assert(std::is_integral_v<Offset> && std::is_unsigned_v<Offset>);
    static_assert(std::is_integral_v<Size> && std::is_unsigned_v<Size>);
    static_assert(std::is_integral_v<Limit> && std::is_unsigned_v<Limit>);
    using Common = std::common_type_t<Offset, Size, Limit>;
    const Common normalizedOffset = static_cast<Common>(offset);
    const Common normalizedSize = static_cast<Common>(size);
    const Common normalizedLimit = static_cast<Common>(limit);
    return normalizedOffset <= normalizedLimit &&
           normalizedSize <= normalizedLimit - normalizedOffset;
}

template <typename T>
[[nodiscard]] constexpr bool checkedAdd(T lhs, T rhs, T& result) noexcept {
    static_assert(std::is_integral_v<T> && std::is_unsigned_v<T>);
    const T maximum = std::numeric_limits<T>::max();
    if (lhs > maximum - rhs) return false;
    result = static_cast<T>(lhs + rhs);
    return true;
}

template <typename T>
[[nodiscard]] constexpr bool checkedMultiply(T lhs, T rhs, T& result) noexcept {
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
[[nodiscard]] constexpr T saturatingAdd(T lhs, T rhs) noexcept {
    static_assert(std::is_integral_v<T> && std::is_unsigned_v<T>);
    const T maximum = std::numeric_limits<T>::max();
    return rhs > maximum - lhs ? maximum : static_cast<T>(lhs + rhs);
}

}  // namespace mosaic::core
