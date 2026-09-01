/*
 * MosaicXEC — XEC translation cache
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: bounded immutable XIR translation cache shared by emulator, DBT and
 * dynamic-code frontends. Entries are generation-keyed and never silently
 * replaced or evicted.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <mosaic/exec/XECBlock.h>
#include <mosaic/exec/XIRAnalysis.h>

namespace mosaic::exec {

struct XIRTranslationMetadata {
    /// Exact guest address reached by natural fallthrough after this block.
    /// Zero means the frontend cannot prove a fallthrough edge.
    uint64_t fallthroughGuestAddress = 0;
};

struct XIRTranslation {
    XECBlockKey key;
    std::vector<XIRInstruction> instructions;
    XIRProgramProfile profile;
    uint64_t contentHash = 0;
    XIRTranslationMetadata metadata{};
};

struct XECTranslationCacheLimits {
    size_t maxBlocks = 4096;
    size_t maxInstructions = 1'048'576;
};

struct XECTranslationCacheSnapshot {
    size_t blockCount = 0;
    size_t instructionCount = 0;
    size_t maxBlocks = 0;
    size_t maxInstructions = 0;
};

class XECTranslationCache {
public:
    explicit XECTranslationCache(XECTranslationCacheLimits limits = {});

    [[nodiscard]] bool insert(XECBlockKey key,
                              std::span<const XIRInstruction> instructions,
                              std::string& diagnostic,
                              XIRTranslationMetadata metadata = {});

    [[nodiscard]] std::shared_ptr<const XIRTranslation> find(XECBlockKey key) const;
    [[nodiscard]] bool erase(XECBlockKey key);
    [[nodiscard]] size_t eraseAddress(uint64_t guestAddress);
    void clear();

    [[nodiscard]] XECTranslationCacheSnapshot snapshot() const;
    [[nodiscard]] XECTranslationCacheLimits limits() const noexcept { return limits_; }

    [[nodiscard]] static uint64_t hashXIR(
        std::span<const XIRInstruction> instructions) noexcept;

private:
    XECTranslationCacheLimits limits_;
    mutable std::shared_mutex mutex_;
    std::unordered_map<XECBlockKey, std::shared_ptr<const XIRTranslation>, XECBlockKeyHash> blocks_;
    size_t instructionCount_ = 0;
};

}  // namespace mosaic::exec
