/*
 * MosaicXEC — guarded pure-region result cache
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECRegionResultCache.h>

#include <atomic>
#include <bit>
#include <limits>
#include <vector>

#include <mosaic/exec/XIRLiveness.h>

namespace mosaic::exec {
namespace {

std::atomic<uint64_t> gNextExecutionPlanIdentity{1};

[[nodiscard]] uint64_t nextExecutionPlanIdentity() noexcept {
    uint64_t identity = gNextExecutionPlanIdentity.fetch_add(1, std::memory_order_relaxed);
    if (identity != 0) return identity;
    // Practically unreachable wraparound path. Never expose zero because zero
    // explicitly means that result caching has not been prepared.
    identity = gNextExecutionPlanIdentity.fetch_add(1, std::memory_order_relaxed);
    return identity == 0 ? 1 : identity;
}

[[nodiscard]] uint64_t mixWord(uint64_t hash, uint64_t value) noexcept {
    value ^= value >> 30U;
    value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27U;
    value *= 0x94d049bb133111ebULL;
    value ^= value >> 31U;
    hash ^= value + 0x9e3779b97f4a7c15ULL + (hash << 6U) + (hash >> 2U);
    return hash;
}

template <typename EntryT>
[[nodiscard]] bool exactInputsMatch(const EntryT& entry,
                                    uint32_t mask,
                                    const XECMachineState& state) noexcept {
    while (mask != 0) {
        const uint32_t index = std::countr_zero(mask);
        if (entry.input[index] != state.registers[index]) return false;
        mask &= mask - 1U;
    }
    return true;
}

[[nodiscard]] XIRInstruction expandFastOperation(
    const XECFastOperation& operation) noexcept {
    return {
        .opcode = operation.opcode,
        .destination = operation.destination,
        .source0 = operation.source0,
        .source1 = operation.source1,
        .immediate = operation.immediate,
    };
}

}  // namespace

bool prepareXECRegionResultCaching(XECCompiledProgram& program,
                                   uint32_t boundaryLiveRegisterMask,
                                   std::string& diagnostic) {
    diagnostic.clear();
    if (program.empty() || program.regionByPC.size() != program.instructions.size()) {
        diagnostic = "result-cache preparation requires a structurally compiled XEC program";
        return false;
    }

    // A newly prepared semantic plan receives a fresh process-local identity.
    // Re-running preparation intentionally invalidates entries produced under a
    // previous live-out contract rather than trying to mutate them in place.
    program.executionPlanIdentity = nextExecutionPlanIdentity();

    try {
        std::vector<XIRInstruction> optimizedView;
        for (auto& region : program.regions) {
            region.resultCacheEligible = false;
            region.liveInRegisterMask = 0;
            region.liveOutRegisterMask = boundaryLiveRegisterMask;

            if (region.constant || region.operationCount == 0) continue;
            if (region.operationOffset > program.fastOperations.size() ||
                region.operationCount > program.fastOperations.size() - region.operationOffset) {
                diagnostic = "result-cache optimized operation range is out of bounds";
                program.executionPlanIdentity = 0;
                return false;
            }

            // Reuse the canonical XIR liveness engine on a temporary view of the
            // *optimized* operations. This drops dependencies severed by folding
            // or dead-write elimination without introducing a second dataflow
            // implementation into the result-cache layer.
            optimizedView.clear();
            optimizedView.reserve(region.operationCount);
            for (uint32_t index = 0; index < region.operationCount; ++index) {
                optimizedView.push_back(expandFastOperation(
                    program.fastOperations[region.operationOffset + index]));
            }

            const auto liveness = buildXIRLivenessPlan(
                optimizedView,
                {
                    .liveOutRegisterMask = boundaryLiveRegisterMask,
                    .predicateLiveOut = false,
                    .preservePreciseObservationState = false,
                });
            if (!liveness.succeeded()) {
                diagnostic = liveness.diagnostic.empty()
                    ? "failed to compute optimized pure-region live inputs for result caching"
                    : liveness.diagnostic;
                program.executionPlanIdentity = 0;
                return false;
            }

            region.liveInRegisterMask = liveness.plan.liveInRegisterMask;
            region.resultCacheEligible = true;
        }
        return true;
    } catch (...) {
        diagnostic = "allocation failure while preparing XEC region result caching";
        program.executionPlanIdentity = 0;
        return false;
    }
}

XECRegionResultCache::XECRegionResultCache(XECRegionResultCacheConfig config)
    : config_(config) {
    if (config_.capacity == 0) config_.capacity = 1;
    if (config_.minimumRegionInstructions == 0) config_.minimumRegionInstructions = 1;
    if (config_.maximumLiveInRegisters == 0) config_.maximumLiveInRegisters = 1;
    if (config_.maximumLiveOutRegisters == 0) config_.maximumLiveOutRegisters = 1;
    entries_.resize(config_.capacity);
}

bool XECRegionResultCache::eligible(const XECCompiledRegion& region) const noexcept {
    if (!region.resultCacheEligible || region.constant || region.operationCount == 0 ||
        region.instructionCount < config_.minimumRegionInstructions)
        return false;
    const auto liveIn = std::popcount(region.liveInRegisterMask);
    const auto liveOut = std::popcount(region.liveOutRegisterMask);
    return liveIn <= config_.maximumLiveInRegisters &&
           liveOut <= config_.maximumLiveOutRegisters;
}

uint64_t XECRegionResultCache::fingerprint(uint64_t planIdentity,
                                          uint32_t regionToken,
                                          uint32_t liveInMask,
                                          const XECMachineState& state) const noexcept {
    uint64_t hash = mixWord(0x584543524553554cULL, planIdentity);
    hash = mixWord(hash, regionToken);
    hash = mixWord(hash, liveInMask);
    uint32_t mask = liveInMask;
    while (mask != 0) {
        const uint32_t index = std::countr_zero(mask);
        hash = mixWord(hash, state.registers[index]);
        mask &= mask - 1U;
    }
    return hash == 0 ? 1 : hash;
}

size_t XECRegionResultCache::slotFor(uint64_t fingerprintValue) const noexcept {
    return static_cast<size_t>(fingerprintValue % entries_.size());
}

bool XECRegionResultCache::tryApply(uint64_t planIdentity,
                                    uint32_t regionToken,
                                    const XECCompiledRegion& region,
                                    XECMachineState& state) noexcept {
    if (!eligible(region) || planIdentity == 0) return false;
    const uint64_t inputFingerprint = fingerprint(
        planIdentity, regionToken, region.liveInRegisterMask, state);
    Entry& entry = entries_[slotFor(inputFingerprint)];
    if (!entry.valid || entry.planIdentity != planIdentity ||
        entry.regionToken != regionToken ||
        entry.inputFingerprint != inputFingerprint ||
        entry.liveInMask != region.liveInRegisterMask ||
        entry.liveOutMask != region.liveOutRegisterMask ||
        !exactInputsMatch(entry, region.liveInRegisterMask, state)) {
        ++misses_;
        return false;
    }

    uint32_t mask = region.liveOutRegisterMask;
    while (mask != 0) {
        const uint32_t index = std::countr_zero(mask);
        state.registers[index] = entry.output[index];
        mask &= mask - 1U;
    }
    ++hits_;
    return true;
}

void XECRegionResultCache::record(uint64_t planIdentity,
                                  uint32_t regionToken,
                                  const XECCompiledRegion& region,
                                  const XECMachineState& before,
                                  const XECMachineState& after) noexcept {
    if (!eligible(region) || planIdentity == 0) return;
    const uint64_t inputFingerprint = fingerprint(
        planIdentity, regionToken, region.liveInRegisterMask, before);
    Entry& entry = entries_[slotFor(inputFingerprint)];
    const bool replacing = entry.valid;

    entry = {};
    entry.planIdentity = planIdentity;
    entry.inputFingerprint = inputFingerprint;
    entry.regionToken = regionToken;
    entry.liveInMask = region.liveInRegisterMask;
    entry.liveOutMask = region.liveOutRegisterMask;

    uint32_t inputMask = region.liveInRegisterMask;
    while (inputMask != 0) {
        const uint32_t index = std::countr_zero(inputMask);
        entry.input[index] = before.registers[index];
        inputMask &= inputMask - 1U;
    }
    uint32_t outputMask = region.liveOutRegisterMask;
    while (outputMask != 0) {
        const uint32_t index = std::countr_zero(outputMask);
        entry.output[index] = after.registers[index];
        outputMask &= outputMask - 1U;
    }
    entry.valid = true;

    ++inserts_;
    if (replacing)
        ++replacements_;
    else
        ++validEntries_;
}

void XECRegionResultCache::clear() noexcept {
    for (auto& entry : entries_) entry = {};
    validEntries_ = 0;
    hits_ = 0;
    misses_ = 0;
    inserts_ = 0;
    replacements_ = 0;
}

XECRegionResultCacheSnapshot XECRegionResultCache::snapshot() const noexcept {
    return {
        .capacity = entries_.size(),
        .validEntries = validEntries_,
        .hits = hits_,
        .misses = misses_,
        .inserts = inserts_,
        .replacements = replacements_,
    };
}

}  // namespace mosaic::exec
