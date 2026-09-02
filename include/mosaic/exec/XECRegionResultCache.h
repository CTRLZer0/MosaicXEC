/*
 * MosaicXEC — guarded pure-region result cache
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: lock-free-per-context memoization for optimized pure XIR regions.
 * Entries compare exact live-in register values before applying cached live-out
 * values. No generated code, pointers or guest memory contents are cached.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <mosaic/exec/XECExecutor.h>

namespace mosaic::exec {

inline constexpr uint8_t kXECRegionResultCacheMaximumRegisters = 8;

/// Computes the exact register live-in set needed to reproduce each optimized
/// pure region under the embedding's architectural live-out contract. This is a
/// compile/control-plane operation and never runs in the execution hot path.
[[nodiscard]] bool prepareXECRegionResultCaching(
    XECCompiledProgram& program,
    uint32_t boundaryLiveRegisterMask,
    std::string& diagnostic);

struct XECRegionResultCacheConfig {
    size_t capacity = 256;
    uint32_t minimumRegionInstructions = 8;
    uint8_t maximumLiveInRegisters = kXECRegionResultCacheMaximumRegisters;
    uint8_t maximumLiveOutRegisters = kXECRegionResultCacheMaximumRegisters;
};

struct XECRegionResultCacheSnapshot {
    size_t capacity = 0;
    size_t validEntries = 0;
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t inserts = 0;
    uint64_t replacements = 0;
};

/// A result cache is intentionally not internally synchronized. Give each CPU
/// execution context/thread its own cache so the hot hit path contains no lock.
/// This also prevents unrelated emulated contexts from polluting one another.
class XECRegionResultCache {
public:
    explicit XECRegionResultCache(XECRegionResultCacheConfig config = {});

    [[nodiscard]] bool eligible(const XECCompiledRegion& region) const noexcept;

    /// On an exact live-in hit, writes only the declared live-out registers.
    /// Program counter and step accounting remain the executor's responsibility.
    [[nodiscard]] bool tryApply(uint64_t planIdentity,
                                uint32_t regionToken,
                                const XECCompiledRegion& region,
                                XECMachineState& state) noexcept;

    /// Records the live-in -> live-out mapping observed for one completed pure
    /// region execution. Direct mapping keeps lookup bounded and branch-light.
    void record(uint64_t planIdentity,
                uint32_t regionToken,
                const XECCompiledRegion& region,
                const XECMachineState& before,
                const XECMachineState& after) noexcept;

    void clear() noexcept;
    [[nodiscard]] XECRegionResultCacheSnapshot snapshot() const noexcept;

private:
    struct InputProbe {
        uint64_t fingerprint = 0;
        uint8_t count = 0;
        std::array<uint8_t, kXECRegionResultCacheMaximumRegisters> indices{};
        std::array<uint64_t, kXECRegionResultCacheMaximumRegisters> values{};
    };

    struct Entry {
        uint64_t planIdentity = 0;
        uint64_t inputFingerprint = 0;
        uint32_t regionToken = 0;
        uint32_t liveInMask = 0;
        uint32_t liveOutMask = 0;
        uint8_t inputCount = 0;
        uint8_t outputCount = 0;
        std::array<uint8_t, kXECRegionResultCacheMaximumRegisters> inputIndices{};
        std::array<uint8_t, kXECRegionResultCacheMaximumRegisters> outputIndices{};
        std::array<uint64_t, kXECRegionResultCacheMaximumRegisters> inputValues{};
        std::array<uint64_t, kXECRegionResultCacheMaximumRegisters> outputValues{};
        bool valid = false;
    };

    [[nodiscard]] InputProbe makeInputProbe(uint64_t planIdentity,
                                            uint32_t regionToken,
                                            uint32_t liveInMask,
                                            const XECMachineState& state) const noexcept;
    [[nodiscard]] size_t slotFor(uint64_t fingerprint) const noexcept;

    XECRegionResultCacheConfig config_{};
    std::vector<Entry> entries_;
    size_t validEntries_ = 0;
    uint64_t hits_ = 0;
    uint64_t misses_ = 0;
    uint64_t inserts_ = 0;
    uint64_t replacements_ = 0;
};

}  // namespace mosaic::exec
