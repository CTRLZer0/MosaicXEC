/*
 * MosaicXEC — canonical kernel coverage analysis
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECCanonicalCoverage.h>

#include <algorithm>
#include <limits>

namespace mosaic::exec {
namespace {

[[nodiscard]] bool topologyEqual(const XECFastOperation& a,
                                 const XECFastOperation& b) noexcept {
    return a.opcode == b.opcode && a.destination == b.destination &&
           a.source0 == b.source0 && a.source1 == b.source1;
}

[[nodiscard]] uint32_t repeatingMotifLength(
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalKernelRegion& region,
    uint32_t maximumMotifLength) noexcept {
    if (!region.enabled || region.operationCount < 2 || maximumMotifLength == 0 ||
        region.operationOffset > canonical.canonicalOperations.size() ||
        region.operationCount >
            canonical.canonicalOperations.size() - region.operationOffset)
        return 0;

    const auto* operations = canonical.canonicalOperations.data() + region.operationOffset;
    const uint32_t limit = std::min<uint32_t>(
        maximumMotifLength, region.operationCount / 2U);
    for (uint32_t length = 1; length <= limit; ++length) {
        if ((region.operationCount % length) != 0)
            continue;
        bool matches = true;
        for (uint32_t index = length; index < region.operationCount; ++index) {
            if (!topologyEqual(operations[index], operations[index % length])) {
                matches = false;
                break;
            }
        }
        if (matches)
            return length;
    }
    return 0;
}

[[nodiscard]] uint64_t saturatingMultiply(uint64_t lhs, uint64_t rhs) noexcept {
    if (lhs == 0 || rhs == 0)
        return 0;
    constexpr uint64_t maximum = std::numeric_limits<uint64_t>::max();
    return lhs > maximum / rhs ? maximum : lhs * rhs;
}

[[nodiscard]] XECCanonicalMotifEvidence evidenceFor(
    uint32_t regionIndex, uint64_t structuralHash,
    std::span<const XECCanonicalMotifEvidence> evidence) noexcept {
    for (const auto& item : evidence) {
        if ((item.regionIndex == regionIndex && item.structuralHash == structuralHash) ||
            (item.regionIndex == 0 && item.structuralHash == structuralHash))
            return item;
    }
    return {};
}

}  // namespace

bool analyzeXECCanonicalCoverage(
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& aot,
    XECCanonicalCoverageReport& output,
    std::string& diagnostic,
    uint32_t maximumMotifLength,
    std::span<const XECCanonicalMotifEvidence> evidence) {
    output = {};
    diagnostic.clear();
    if (canonical.regions.size() != aot.regions.size()) {
        diagnostic = "canonical coverage analysis requires matching AOT regions";
        return false;
    }

    try {
        output.candidates.reserve(canonical.regions.size());
        for (size_t index = 0; index < canonical.regions.size(); ++index) {
            const auto& region = canonical.regions[index];
            if (!region.enabled || region.operationCount == 0)
                continue;

            ++output.canonicalRegions;
            output.totalCanonicalOperations += region.operationCount;
            const bool covered = aot.regions[index].enabled;
            if (covered) {
                ++output.aotCoveredRegions;
                output.aotCoveredOperations += region.operationCount;
            }

            const uint32_t motifLength = repeatingMotifLength(
                canonical, region, maximumMotifLength);
            if (motifLength == 0)
                continue;

            output.repeatedMotifOperations += region.operationCount;
            const auto dynamic = evidenceFor(
                static_cast<uint32_t>(index), region.structuralHash, evidence);
            const uint64_t priority = saturatingMultiply(
                saturatingMultiply(dynamic.dynamicFrequency, region.operationCount),
                dynamic.estimatedSavedHostWork);
            output.candidates.push_back({
                .structuralHash = region.structuralHash,
                .regionIndex = static_cast<uint32_t>(index),
                .operationCount = region.operationCount,
                .motifLength = motifLength,
                .repetitions = region.operationCount / motifLength,
                .slotCount = region.slotCount,
                .alreadyCovered = covered,
                .dynamicFrequency = dynamic.dynamicFrequency,
                .estimatedSavedHostWork = dynamic.estimatedSavedHostWork,
                .priorityScore = priority,
            });
        }

        std::sort(output.candidates.begin(), output.candidates.end(),
                  [](const XECCanonicalMotifCandidate& a,
                     const XECCanonicalMotifCandidate& b) {
                      if (a.priorityScore != b.priorityScore)
                          return a.priorityScore > b.priorityScore;
                      if (a.alreadyCovered != b.alreadyCovered)
                          return !a.alreadyCovered;
                      if (a.operationCount != b.operationCount)
                          return a.operationCount > b.operationCount;
                      if (a.motifLength != b.motifLength)
                          return a.motifLength < b.motifLength;
                      return a.structuralHash < b.structuralHash;
                  });
    } catch (...) {
        diagnostic = "failed to allocate canonical coverage report";
        output = {};
        return false;
    }
    return true;
}

}  // namespace mosaic::exec
