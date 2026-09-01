/*
 * MosaicXEC — checked arithmetic primitives
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once

#include <limits>
#include <type_traits>

namespace mosaic::exec {

template <typename Offset, typename Size, typename Limit>
[[nodiscard]] constexpr bool xecRangeFits(Offset offset, Size size, Limit limit) noexcept {
    static_assert(std::is_integral_v<Offset> && std::is_unsigned_v<Offset>);
    static_assert(std::is_integral_v<Size> && std::is_unsigned_v<Size>);
    static_assert(std::is_integral_v<Limit> && std::is_unsigned_v<Limit>);
    using Common = std::common_type_t<Offset, Size, Limit>;
    const Common o = static_cast<Common>(offset);
    const Common s = static_cast<Common>(size);
    const Common l = static_cast<Common>(limit);
    return o <= l && s <= l - o;
}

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
    if (lhs == 0 || rhs == 0) { result = 0; return true; }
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
