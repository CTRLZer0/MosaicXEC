/*
 * MosaicXEC — optimized execution plan cache
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: bounded cache for immutable validated/optimized CPU execution plans.
 * The cache stores data plans only; it never stores generated host code.
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <mosaic/exec/XECRegionOptimizer.h>

namespace mosaic::exec {

struct XECExecutionPlanCacheLimits {
    size_t maxPlans = 4096;
    size_t maxInstructions = 1U << 20U;
    size_t maxFastOperations = 1U << 20U;
};

struct XECExecutionPlanCacheSnapshot {
    size_t planCount = 0;
    size_t instructionCount = 0;
    size_t fastOperationCount = 0;
    uint64_t hits = 0;
    uint64_t misses = 0;
    /// Plans returned successfully without insertion because cache capacity or
    /// cache-metadata allocation prevented retention. Execution never depends on
    /// the cache being able to store an otherwise valid plan.
    uint64_t bypasses = 0;
};

/// Session-local cache for the expensive XIR -> validated/fused/optimized plan
/// pipeline. Hashes are only bucket selectors: a hit is accepted only after an
/// exact canonical-XIR comparison, so hash collisions cannot alias programs.
class XECExecutionPlanCache {
public:
    explicit XECExecutionPlanCache(XECExecutionPlanCacheLimits limits = {});

    [[nodiscard]] bool getOrCompile(
        std::span<const XIRInstruction> source,
        std::shared_ptr<const XECCompiledProgram>& plan,
        bool& cacheHit,
        std::string& diagnostic,
        XECRegionOptimizationOptions options = {});

    void clear();
    [[nodiscard]] XECExecutionPlanCacheSnapshot snapshot() const;
    [[nodiscard]] XECExecutionPlanCacheLimits limits() const noexcept { return limits_; }

private:
    struct Entry {
        uint32_t boundaryLiveRegisterMask = 0xffffffffU;
        std::shared_ptr<const XECCompiledProgram> plan;
    };

    [[nodiscard]] static uint64_t bucketKey(
        std::span<const XIRInstruction> source,
        uint32_t boundaryLiveRegisterMask) noexcept;

    XECExecutionPlanCacheLimits limits_{};
    mutable std::shared_mutex mutex_;
    std::unordered_map<uint64_t, std::vector<Entry>> buckets_;
    size_t planCount_ = 0;
    size_t instructionCount_ = 0;
    size_t fastOperationCount_ = 0;
    std::atomic<uint64_t> hits_{0};
    std::atomic<uint64_t> misses_{0};
    std::atomic<uint64_t> bypasses_{0};
};

}  // namespace mosaic::exec
