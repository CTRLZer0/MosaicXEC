/* MosaicXEC canonical coverage contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <cassert>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <mosaic/exec/XECCanonicalCoverage.h>
#include <mosaic/exec/XECCanonicalKernelPlan.h>
#include <mosaic/exec/XECExecutionPlanCache.h>

using namespace mosaic::exec;

namespace {
XIRInstruction op(XIROpcode code, uint32_t d, uint32_t a, uint32_t b) {
    return {static_cast<uint32_t>(code), d, a, b, 0};
}

std::vector<XIRInstruction> makeUncoveredRepeatedMotif() {
    std::vector<XIRInstruction> source;
    for (uint32_t i = 0; i < 8; ++i) {
        source.push_back(op(XIROpcode::Add, 2, 0, 1));
        source.push_back(op(XIROpcode::BitXor, 0, 2, 1));
    }
    return source;
}
}

int main() {
    const auto source = makeUncoveredRepeatedMotif();
    constexpr uint32_t liveOut = (uint32_t{1} << 0) | (uint32_t{1} << 1);

    XECExecutionPlanCache cache;
    std::shared_ptr<const XECCompiledProgram> program;
    std::string diagnostic;
    bool hit = false;
    assert(cache.getOrCompile(
        source, program, hit, diagnostic,
        {.boundaryLiveRegisterMask = liveOut}));
    assert(program && program->regions.size() == 1);

    XECCanonicalKernelPlan canonical;
    assert(buildXECCanonicalKernelPlan(*program, canonical, diagnostic));
    XECCanonicalAOTPlan aot;
    assert(buildXECCanonicalAOTPlan(*program, canonical, aot, diagnostic));
    assert(aot.enabledRegions == 0);

    XECCanonicalCoverageReport report;
    assert(analyzeXECCanonicalCoverage(canonical, aot, report, diagnostic, 16));
    assert(report.canonicalRegions == 1);
    assert(report.aotCoveredRegions == 0);
    assert(report.aotCoveredOperations == 0);
    assert(report.totalCanonicalOperations == source.size());
    assert(report.repeatedMotifOperations == source.size());
    assert(report.candidates.size() == 1);
    assert(!report.candidates[0].alreadyCovered);
    assert(report.candidates[0].motifLength == 2);
    assert(report.candidates[0].repetitions == 8);
    assert(report.candidates[0].operationCount == source.size());

    // Dynamic evidence ranks motifs by frequency × represented operations ×
    // estimated saved host work, without changing the execution plan.
    const XECCanonicalMotifEvidence evidence{
        .regionIndex = report.candidates[0].regionIndex,
        .structuralHash = report.candidates[0].structuralHash,
        .dynamicFrequency = 3,
        .estimatedSavedHostWork = 5,
    };
    XECCanonicalCoverageReport ranked;
    assert(analyzeXECCanonicalCoverage(
        canonical, aot, ranked, diagnostic, 16, {&evidence, 1}));
    assert(ranked.candidates.size() == 1);
    assert(ranked.candidates[0].dynamicFrequency == 3);
    assert(ranked.candidates[0].estimatedSavedHostWork == 5);
    assert(ranked.candidates[0].priorityScore == 3 * source.size() * 5);

    return 0;
}
