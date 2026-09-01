/*
 * MosaicXEC — persistent XIR translation image
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: host-neutral persistence for validated XIR translations. Runtime guest
 * addresses remain process-local and are rebound by the embedding frontend.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <mosaic/exec/XECPersistentState.h>
#include <mosaic/exec/XECTranslationCache.h>

namespace mosaic::exec {

inline constexpr uint32_t kXECTranslationImageFormatVersion = 1;

struct XECTranslationImageLimits {
    size_t maxBlocks = 4096;
    size_t maxInstructions = 1'048'576;
    size_t maxBlobBytes = 64U * 1024U * 1024U;
};

struct XECTranslationImageSnapshot {
    size_t blockCount = 0;
    size_t instructionCount = 0;
};

/// Persistent XIR image keyed by stable frontend identities. It contains only
/// validated XIR and stable fallthrough relationships; runtime addresses,
/// executable host code and live state are deliberately excluded.
class XECTranslationImage {
public:
    explicit XECTranslationImage(XECTranslationImageLimits limits = {});

    /// Captures translations referenced by the supplied runtime bindings.
    /// A binding identity content hash must match the cached XIR exactly.
    [[nodiscard]] bool capture(
        std::span<const XECPersistentBlockBinding> bindings,
        const XECTranslationCache& cache,
        std::string& diagnostic);

    /// Restores matching entries into a fresh runtime cache using current
    /// address/generation bindings. The target cache must be empty so restore is
    /// transactional from the embedding host's point of view.
    [[nodiscard]] size_t restore(
        std::span<const XECPersistentBlockBinding> bindings,
        XECTranslationCache& cache,
        std::string& diagnostic) const;

    [[nodiscard]] bool erase(XECPersistentWorkloadIdentity identity);
    void clear();

    [[nodiscard]] XECTranslationImageSnapshot snapshot() const noexcept;
    [[nodiscard]] XECTranslationImageLimits limits() const noexcept { return limits_; }

    [[nodiscard]] bool serialize(std::vector<std::byte>& blob,
                                 std::string& diagnostic) const;
    [[nodiscard]] static bool deserialize(
        std::span<const std::byte> blob,
        XECTranslationImage& image,
        std::string& diagnostic,
        XECTranslationImageLimits limits = {});

private:
    struct Entry {
        std::vector<XIRInstruction> instructions;
        bool hasFallthrough = false;
        XECPersistentWorkloadIdentity fallthrough{};
    };

    XECTranslationImageLimits limits_{};
    size_t instructionCount_ = 0;
    std::unordered_map<XECPersistentWorkloadIdentity, Entry,
                       XECPersistentWorkloadIdentityHash> entries_;
};

}  // namespace mosaic::exec
