/*
 * MosaicXEC — canonical kernel coverage analysis
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: data-only coverage and repeated-motif discovery for growing the
 * bounded signed AOT catalog from observed canonical structures rather than an
 * exponential opcode product.
 */
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <mosaic/exec/XECCanonicalAOTExecutor.h>

namespace mosaic::exec {

struct XECCanonicalMotifCandidate {
    uint64_t structuralHash = 0;
    uint32_t regionIndex = 0;
    uint32_t operationCount = 0;
    uint32_t motifLength = 0;
    uint32_t repetitions = 0;
    uint8_t slotCount = 0;
    bool alreadyCovered = false;
    /// Factual execution evidence supplied by a trace profiler. Zero means
    /// that no dynamic evidence was available for this structural motif.
    uint64_t dynamicFrequency = 0;
    uint64_t estimatedSavedHostWork = 0;
    uint64_t priorityScore = 0;
};

struct XECCanonicalMotifEvidence {
    uint32_t regionIndex = 0;
    uint64_t structuralHash = 0;
    uint64_t dynamicFrequency = 0;
    /// Estimated host work saved by one execution of this motif. This is
    /// supplied by the trace/front-end profiler, never inferred from a
    /// benchmark's wall-clock result.
    uint64_t estimatedSavedHostWork = 0;
};

struct XECCanonicalCoverageReport {
    uint64_t totalCanonicalOperations = 0;
    uint64_t aotCoveredOperations = 0;
    uint64_t repeatedMotifOperations = 0;
    uint32_t canonicalRegions = 0;
    uint32_t aotCoveredRegions = 0;
    std::vector<XECCanonicalMotifCandidate> candidates;

    [[nodiscard]] double aotCoverage() const noexcept {
        return totalCanonicalOperations == 0
            ? 0.0
            : static_cast<double>(aotCoveredOperations) /
                  static_cast<double>(totalCanonicalOperations);
    }

    [[nodiscard]] double repeatedMotifCoverage() const noexcept {
        return totalCanonicalOperations == 0
            ? 0.0
            : static_cast<double>(repeatedMotifOperations) /
                  static_cast<double>(totalCanonicalOperations);
    }
};

/// Finds compact repeated canonical motifs that could justify a future static
/// kernel. Immediate values are operand data and do not affect topology matches.
/// The report is descriptive evidence only; it never changes runtime policy.
[[nodiscard]] bool analyzeXECCanonicalCoverage(
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& aot,
    XECCanonicalCoverageReport& output,
    std::string& diagnostic,
    uint32_t maximumMotifLength = 16,
    std::span<const XECCanonicalMotifEvidence> evidence = {});

}  // namespace mosaic::exec
