/* MosaicXEC static AOT stencil contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include <mosaic/exec/XECExecutionPlanCache.h>
#include <mosaic/exec/XECRegionResultCache.h>
#include <mosaic/exec/XECStaticStencil.h>

using namespace mosaic::exec;

namespace {
XIRInstruction op(XIROpcode code, uint32_t dst = 0, uint32_t s0 = 0,
                  uint32_t s1 = 0, uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), dst, s0, s1, imm};
}
}

int main() {
    const std::array binaryProgram = {
        op(XIROpcode::Add, 2, 0, 1),
        op(XIROpcode::BitXor, 3, 2, 1),
        op(XIROpcode::ShiftLeft, 4, 3, 1),
        op(XIROpcode::BitOr, 5, 4, 2),
        op(XIROpcode::Subtract, 6, 5, 1),
        op(XIROpcode::BitAnd, 7, 6, 0),
        op(XIROpcode::Add, 8, 7, 2),
        op(XIROpcode::BitXor, 9, 8, 3),
    };

    XECExecutionPlanCache plans;
    std::shared_ptr<const XECCompiledProgram> compiled;
    std::string diagnostic;
    bool hit = false;
    assert(plans.getOrCompile(binaryProgram, compiled, hit, diagnostic));
    assert(!hit && compiled);

    XECStaticStencilPlan stencils;
    assert(buildXECStaticStencilPlan(*compiled, stencils, diagnostic));
    assert(stencils.executionPlanIdentity == compiled->executionPlanIdentity);
    assert(stencils.regions.size() == compiled->regions.size());
    assert(stencils.regions.size() == 1);
    assert(stencils.regions[0].enabled);
    assert(stencils.regions[0].chunkCount == 3); // 3 + 3 + 2
    assert(stencils.coveredXIRInstructions == binaryProgram.size());
    assert(stencils.coveredFastOperations == binaryProgram.size());

    std::array<std::byte, 1> memory{};
    XECCPUExecutor baseline;
    XECStaticStencilExecutor stencilExecutor;

    XECMachineState expected{};
    expected.registers[0] = 3;
    expected.registers[1] = 5;
    const auto baselineResult = baseline.execute(
        *compiled, memory, expected, binaryProgram.size());
    assert(baselineResult.status == XECStatus::BudgetExhausted);

    XECMachineState actual{};
    actual.registers[0] = 3;
    actual.registers[1] = 5;
    const auto stencilResult = stencilExecutor.execute(
        *compiled, stencils, memory, actual, binaryProgram.size());
    assert(stencilResult.status == XECStatus::BudgetExhausted);
    assert(actual.programCounter == expected.programCounter);
    assert(actual.steps == expected.steps);
    assert(actual.predicate == expected.predicate);
    for (size_t index = 0; index < 32; ++index)
        assert(actual.registers[index] == expected.registers[index]);

    // A partial budget cannot enter a whole-region stencil; the baseline path
    // must preserve exact instruction-granular semantics.
    XECMachineState partialExpected{};
    partialExpected.registers[0] = 3;
    partialExpected.registers[1] = 5;
    const auto partialBaseline = baseline.execute(
        *compiled, memory, partialExpected, 5);
    XECMachineState partialActual{};
    partialActual.registers[0] = 3;
    partialActual.registers[1] = 5;
    const auto partialStencil = stencilExecutor.execute(
        *compiled, stencils, memory, partialActual, 5);
    assert(partialStencil.status == partialBaseline.status);
    assert(partialActual.programCounter == partialExpected.programCounter);
    assert(partialActual.steps == partialExpected.steps);
    for (size_t index = 0; index < 32; ++index)
        assert(partialActual.registers[index] == partialExpected.registers[index]);

    // Stencils and result memoization compose: a first miss executes through the
    // precompiled stencil catalog, while an exact second input skips the region.
    constexpr uint32_t liveOut = uint32_t{1} << 9;
    std::shared_ptr<const XECCompiledProgram> narrow;
    assert(plans.getOrCompile(
        binaryProgram, narrow, hit, diagnostic,
        {.boundaryLiveRegisterMask = liveOut}));
    XECStaticStencilPlan narrowStencils;
    assert(buildXECStaticStencilPlan(*narrow, narrowStencils, diagnostic));
    XECRegionResultCache results({
        .capacity = 16,
        .minimumRegionInstructions = 8,
        .maximumLiveInRegisters = 2,
        .maximumLiveOutRegisters = 1,
    });

    XECMachineState first{};
    first.registers[0] = 3;
    first.registers[1] = 5;
    assert(stencilExecutor.execute(
        *narrow, narrowStencils, memory, first, binaryProgram.size(), &results).status ==
        XECStatus::BudgetExhausted);
    const uint64_t expectedLiveOut = first.registers[9];
    auto stats = results.snapshot();
    assert(stats.misses == 1 && stats.hits == 0);

    XECMachineState secondState{};
    secondState.registers[0] = 3;
    secondState.registers[1] = 5;
    assert(stencilExecutor.execute(
        *narrow, narrowStencils, memory, secondState, binaryProgram.size(), &results).status ==
        XECStatus::BudgetExhausted);
    assert(secondState.registers[9] == expectedLiveOut);
    stats = results.snapshot();
    assert(stats.hits == 1 && stats.misses == 1);

    // A region containing a Move is intentionally outside the first stencil
    // catalog and must cleanly fall back rather than partially stencilize it.
    const std::array unsupportedProgram = {
        op(XIROpcode::Move, 1, 0),
        op(XIROpcode::Add, 2, 1, 0),
        op(XIROpcode::BitXor, 3, 2, 0),
        op(XIROpcode::Add, 4, 3, 0),
    };
    std::shared_ptr<const XECCompiledProgram> unsupported;
    assert(plans.getOrCompile(unsupportedProgram, unsupported, hit, diagnostic));
    XECStaticStencilPlan unsupportedStencils;
    assert(buildXECStaticStencilPlan(*unsupported, unsupportedStencils, diagnostic));
    assert(!unsupportedStencils.regions[0].enabled);

    XECMachineState fallbackExpected{};
    fallbackExpected.registers[0] = 7;
    (void)baseline.execute(*unsupported, memory, fallbackExpected, unsupportedProgram.size());
    XECMachineState fallbackActual{};
    fallbackActual.registers[0] = 7;
    (void)stencilExecutor.execute(
        *unsupported, unsupportedStencils, memory, fallbackActual, unsupportedProgram.size());
    for (size_t index = 0; index < 32; ++index)
        assert(fallbackActual.registers[index] == fallbackExpected.registers[index]);

    return 0;
}
