/*
 * MosaicXEC — guarded pure-region result cache
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECRegionResultCache.h>

#include <atomic>
#include <bit>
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
    if (config_.maximumLiveInRegisters > kXECRegionResultCacheMaximumRegisters)
        config_.maximumLiveInRegisters = kXECRegionResultCacheMaximumRegisters;
    if (config_.maximumLiveOutRegisters > kXECRegionResultCacheMaximumRegisters)
        config_.maximumLiveOutRegisters = kXECRegionResultCacheMaximumRegisters;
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

XECRegionResultCache::InputProbe XECRegionResultCache::makeInputProbe(
    uint64_t planIdentity,
    uint32_t regionToken,
    uint32_t liveInMask,
    const XECMachineState& state) const noexcept {
    InputProbe probe;
    uint64_t hash = mixWord(0x584543524553554cULL, planIdentity);
    hash = mixWord(hash, regionToken);
    hash = mixWord(hash, liveInMask);

    uint32_t mask = liveInMask;
    while (mask != 0 && probe.count < kXECRegionResultCacheMaximumRegisters) {
        const uint32_t index = std::countr_zero(mask);
        const uint64_t value = state.registers[index];
        probe.indices[probe.count] = static_cast<uint8_t>(index);
        probe.values[probe.count] = value;
        ++probe.count;
        hash = mixWord(hash, value);
        mask &= mask - 1U;
    }
    probe.fingerprint = hash == 0 ? 1 : hash;
    return probe;
}

size_t XECRegionResultCache::slotFor(uint64_t fingerprintValue) const noexcept {
    return static_cast<size_t>(fingerprintValue % entries_.size());
}

bool XECRegionResultCache::tryApply(uint64_t planIdentity,
                                    uint32_t regionToken,
                                    const XECCompiledRegion& region,
                                    XECMachineState& state) noexcept {
    if (!eligible(region) || planIdentity == 0) return false;

    const InputProbe probe = makeInputProbe(
        planIdentity, regionToken, region.liveInRegisterMask, state);
    Entry& entry = entries_[slotFor(probe.fingerprint)];
    if (!entry.valid || entry.planIdentity != planIdentity ||
        entry.regionToken != regionToken ||
        entry.inputFingerprint != probe.fingerprint ||
        entry.liveInMask != region.liveInRegisterMask ||
        entry.liveOutMask != region.liveOutRegisterMask ||
        entry.inputCount != probe.count) {
        ++misses_;
        return false;
    }

    for (uint8_t i = 0; i < probe.count; ++i) {
        if (entry.inputIndices[i] != probe.indices[i] ||
            entry.inputValues[i] != probe.values[i]) {
            ++misses_;
            return false;
        }
    }

    for (uint8_t i = 0; i < entry.outputCount; ++i)
        state.registers[entry.outputIndices[i]] = entry.outputValues[i];

    ++hits_;
    return true;
}

void XECRegionResultCache::record(uint64_t planIdentity,
                                  uint32_t regionToken,
                                  const XECCompiledRegion& region,
                                  const XECMachineState& before,
                                  const XECMachineState& after) noexcept {
    if (!eligible(region) || planIdentity == 0) return;

    const InputProbe probe = makeInputProbe(
        planIdentity, regionToken, region.liveInRegisterMask, before);
    Entry& entry = entries_[slotFor(probe.fingerprint)];
    const bool replacing = entry.valid;

    entry = {};
    entry.planIdentity = planIdentity;
    entry.inputFingerprint = probe.fingerprint;
    entry.regionToken = regionToken;
    entry.liveInMask = region.liveInRegisterMask;
    entry.liveOutMask = region.liveOutRegisterMask;
    entry.inputCount = probe.count;
    for (uint8_t i = 0; i < probe.count; ++i) {
        entry.inputIndices[i] = probe.indices[i];
        entry.inputValues[i] = probe.values[i];
    }

    uint32_t outputMask = region.liveOutRegisterMask;
    while (outputMask != 0 &&
           entry.outputCount < kXECRegionResultCacheMaximumRegisters) {
        const uint32_t index = std::countr_zero(outputMask);
        entry.outputIndices[entry.outputCount] = static_cast<uint8_t>(index);
        entry.outputValues[entry.outputCount] = after.registers[index];
        ++entry.outputCount;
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
