/*
 * MosaicXEC — optimized execution plan cache
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECExecutionPlanCache.h>

#include <algorithm>
#include <exception>
#include <mutex>

#include <mosaic/exec/XECRegionResultCache.h>
#include <mosaic/exec/XIRAnalysis.h>

namespace mosaic::exec {
namespace {

[[nodiscard]] bool sameXIR(std::span<const XIRInstruction> lhs,
                           std::span<const XIRInstruction> rhs) noexcept {
    return lhs.size() == rhs.size() && std::equal(lhs.begin(), lhs.end(), rhs.begin());
}

[[nodiscard]] uint64_t mix(uint64_t value) noexcept {
    value ^= value >> 30U;
    value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27U;
    value *= 0x94d049bb133111ebULL;
    value ^= value >> 31U;
    return value;
}

}  // namespace

XECExecutionPlanCache::XECExecutionPlanCache(XECExecutionPlanCacheLimits limits)
    : limits_(limits) {
    if (limits_.maxPlans == 0) limits_.maxPlans = 1;
    if (limits_.maxInstructions == 0) limits_.maxInstructions = 1;
    if (limits_.maxFastOperations == 0) limits_.maxFastOperations = 1;
}

uint64_t XECExecutionPlanCache::bucketKey(
    std::span<const XIRInstruction> source,
    uint32_t boundaryLiveRegisterMask) noexcept {
    uint64_t key = hashXIRContent(source);
    key ^= static_cast<uint64_t>(boundaryLiveRegisterMask) * 0x9e3779b97f4a7c15ULL;
    return mix(key);
}

bool XECExecutionPlanCache::getOrCompile(
    std::span<const XIRInstruction> source,
    std::shared_ptr<const XECCompiledProgram>& plan,
    bool& cacheHit,
    std::string& diagnostic,
    XECRegionOptimizationOptions options) {
    plan.reset();
    cacheHit = false;
    diagnostic.clear();

    if (source.empty()) {
        diagnostic = "execution plan cache cannot compile empty XIR";
        return false;
    }

    const uint64_t key = bucketKey(source, options.boundaryLiveRegisterMask);
    {
        std::shared_lock lock(mutex_);
        const auto bucket = buckets_.find(key);
        if (bucket != buckets_.end()) {
            for (const auto& entry : bucket->second) {
                if (entry.boundaryLiveRegisterMask != options.boundaryLiveRegisterMask ||
                    !entry.plan || !sameXIR(entry.plan->instructions, source))
                    continue;
                plan = entry.plan;
                cacheHit = true;
                hits_.fetch_add(1, std::memory_order_relaxed);
                return true;
            }
        }
    }

    misses_.fetch_add(1, std::memory_order_relaxed);

    XECCompiledProgram candidate;
    XECRegionOptimizationStats optimizationStats;
    if (!XECCompiler::compile(source, candidate, diagnostic))
        return false;
    if (!optimizeXECCompiledRegions(candidate, optimizationStats, diagnostic, options))
        return false;
    if (!prepareXECRegionResultCaching(
            candidate, options.boundaryLiveRegisterMask, diagnostic))
        return false;

    std::shared_ptr<const XECCompiledProgram> immutable;
    try {
        immutable = std::make_shared<const XECCompiledProgram>(std::move(candidate));
    } catch (const std::exception&) {
        diagnostic = "failed to allocate immutable XEC execution plan";
        return false;
    }

    const size_t candidateInstructions = immutable->instructions.size();
    const size_t candidateFastOperations = immutable->fastOperations.size();

    std::unique_lock lock(mutex_);
    const auto existingBucket = buckets_.find(key);
    if (existingBucket != buckets_.end()) {
        for (const auto& entry : existingBucket->second) {
            if (entry.boundaryLiveRegisterMask != options.boundaryLiveRegisterMask ||
                !entry.plan || !sameXIR(entry.plan->instructions, source))
                continue;
            plan = entry.plan;
            cacheHit = true;
            hits_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
    }

    // Capacity is a cache policy, not an execution requirement. A valid newly
    // compiled plan always remains usable even when this cache cannot retain it.
    const bool planCapacity = planCount_ >= limits_.maxPlans;
    const bool instructionCapacity =
        candidateInstructions > limits_.maxInstructions - instructionCount_;
    const bool operationCapacity =
        candidateFastOperations > limits_.maxFastOperations - fastOperationCount_;
    if (planCapacity || instructionCapacity || operationCapacity) {
        plan = std::move(immutable);
        bypasses_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    try {
        auto [bucketIt, insertedBucket] = buckets_.try_emplace(key);
        (void)insertedBucket;
        bucketIt->second.push_back({
            .boundaryLiveRegisterMask = options.boundaryLiveRegisterMask,
            .plan = immutable,
        });
    } catch (const std::exception&) {
        // Cache metadata allocation failure is likewise non-fatal: the caller
        // still receives the fully prepared immutable plan.
        plan = std::move(immutable);
        bypasses_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    ++planCount_;
    instructionCount_ += candidateInstructions;
    fastOperationCount_ += candidateFastOperations;
    plan = std::move(immutable);
    return true;
}

void XECExecutionPlanCache::clear() {
    std::unique_lock lock(mutex_);
    buckets_.clear();
    planCount_ = 0;
    instructionCount_ = 0;
    fastOperationCount_ = 0;
    hits_.store(0, std::memory_order_relaxed);
    misses_.store(0, std::memory_order_relaxed);
    bypasses_.store(0, std::memory_order_relaxed);
}

XECExecutionPlanCacheSnapshot XECExecutionPlanCache::snapshot() const {
    std::shared_lock lock(mutex_);
    return {
        .planCount = planCount_,
        .instructionCount = instructionCount_,
        .fastOperationCount = fastOperationCount_,
        .hits = hits_.load(std::memory_order_relaxed),
        .misses = misses_.load(std::memory_order_relaxed),
        .bypasses = bypasses_.load(std::memory_order_relaxed),
    };
}

}  // namespace mosaic::exec
