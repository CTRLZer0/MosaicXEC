/*
 * MosaicXEC — per-execution guest memory boundary
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: guest-addressed memory contract for emulator/runtime frontends. A
 * contiguous aperture remains the zero-callback fast path; sparse/MMIO-backed
 * address spaces can provide read/write callbacks without becoming process-wide
 * XECHostServices.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace mosaic::exec {

using XECGuestMemoryRead = bool (*)(void* userContext,
                                    uint64_t guestAddress,
                                    std::span<std::byte> output) noexcept;
using XECGuestMemoryWrite = bool (*)(void* userContext,
                                     uint64_t guestAddress,
                                     std::span<const std::byte> input) noexcept;

struct XECGuestMemory {
    /// Optional directly-addressable guest aperture. Accesses inside this range
    /// copy directly without entering callback code.
    std::span<std::byte> aperture{};
    uint64_t apertureBase = 0;

    /// Optional sparse/MMIO fallback. The embedding runtime owns userContext and
    /// must keep it alive for the duration of execute().
    void* userContext = nullptr;
    XECGuestMemoryRead readFallback = nullptr;
    XECGuestMemoryWrite writeFallback = nullptr;

    [[nodiscard]] bool read(uint64_t guestAddress,
                            std::span<std::byte> output) const noexcept {
        if (output.empty()) return true;

        if (guestAddress >= apertureBase) {
            const uint64_t relative64 = guestAddress - apertureBase;
            if (relative64 <= aperture.size()) {
                const size_t relative = static_cast<size_t>(relative64);
                if (output.size() <= aperture.size() - relative) {
                    std::memcpy(output.data(), aperture.data() + relative, output.size());
                    return true;
                }
            }
        }

        return readFallback && readFallback(userContext, guestAddress, output);
    }

    [[nodiscard]] bool write(uint64_t guestAddress,
                             std::span<const std::byte> input) const noexcept {
        if (input.empty()) return true;

        if (guestAddress >= apertureBase) {
            const uint64_t relative64 = guestAddress - apertureBase;
            if (relative64 <= aperture.size()) {
                const size_t relative = static_cast<size_t>(relative64);
                if (input.size() <= aperture.size() - relative) {
                    std::memcpy(aperture.data() + relative, input.data(), input.size());
                    return true;
                }
            }
        }

        return writeFallback && writeFallback(userContext, guestAddress, input);
    }
};

[[nodiscard]] inline XECGuestMemory xecContiguousGuestMemory(
    std::span<std::byte> bytes,
    uint64_t guestBase = 0) noexcept {
    return {
        .aperture = bytes,
        .apertureBase = guestBase,
    };
}

}  // namespace mosaic::exec
