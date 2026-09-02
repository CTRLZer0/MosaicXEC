/* MosaicXEC replicated CPU dispatch contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include <mosaic/exec/XECExecutionPlanCache.h>
#include <mosaic/exec/XECRegionResultCache.h>
#include <mosaic/exec/XECReplicatedExecutor.h>

using namespace mosaic::exec;

namespace {
XIRInstruction op(XIROpcode code, uint32_t dst = 0, uint32_t s0 = 0,
                  uint32_t s1 = 0, uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), dst, s0, s1, imm};
}
}

int main() {
    const std::array program = {
        op(XIROpcode::Move, 1, 0),
        op(XIROpcode::Add, 2, 1, 0),
        op(XIROpcode::BitXor, 3, 2, 0),
        op(XIROpcode::ShiftRight, 4, 3, 0),
        op(XIROpcode::BitOr, 5, 4, 2),
        op(XIROpcode::Subtract, 6, 5, 0),
        op(XIROpcode::BitAnd, 7, 6, 3),
        op(XIROpcode::Add, 8, 7, 1),
        op(XIROpcode::BitXor, 9, 8, 2),
        op(XIROpcode::Add, 10, 9, 0),
        op(XIROpcode::Subtract, 11, 10, 1),
    };

    XECExecutionPlanCache plans;
    std::shared_ptr<const XECCompiledProgram> compiled;
    std::string diagnostic;
    bool hit = false;
    assert(plans.getOrCompile(program, compiled, hit, diagnostic));
    assert(compiled && compiled->regions.size() == 1);

    XECCPUExecutor baseline;
    XECReplicatedCPUExecutor replicated;
    std::array<std::byte, 1> memory{};

    XECMachineState expected{};
    expected.registers[0] = 9;
    const auto baselineResult = baseline.execute(
        *compiled, memory, expected, program.size());
    assert(baselineResult.status == XECStatus::BudgetExhausted);

    XECMachineState actual{};
    actual.registers[0] = 9;
    const auto replicatedResult = replicated.execute(
        *compiled, memory, actual, program.size());
    assert(replicatedResult.status == XECStatus::BudgetExhausted);
    assert(actual.programCounter == expected.programCounter);
    assert(actual.steps == expected.steps);
    assert(actual.predicate == expected.predicate);
    for (size_t i = 0; i < 32; ++i)
        assert(actual.registers[i] == expected.registers[i]);

    // Tail handling (11 ops = 8-wide steady state + 3 tail ops) is part of the
    // semantic contract, not just the benchmark implementation.
    assert(compiled->regions[0].operationCount == program.size());
    assert(program.size() > kXECReplicatedDispatchWidth);

    // Partial budgets must take the baseline path and remain exactly equivalent.
    XECMachineState partialExpected{};
    partialExpected.registers[0] = 9;
    (void)baseline.execute(*compiled, memory, partialExpected, 7);
    XECMachineState partialActual{};
    partialActual.registers[0] = 9;
    (void)replicated.execute(*compiled, memory, partialActual, 7);
    assert(partialActual.programCounter == partialExpected.programCounter);
    assert(partialActual.steps == partialExpected.steps);
    for (size_t i = 0; i < 32; ++i)
        assert(partialActual.registers[i] == partialExpected.registers[i]);

    // The replicated tier composes with a narrow live-out result cache.
    constexpr uint32_t liveOut = uint32_t{1} << 11;
    std::shared_ptr<const XECCompiledProgram> narrow;
    assert(plans.getOrCompile(
        program, narrow, hit, diagnostic,
        {.boundaryLiveRegisterMask = liveOut}));
    XECRegionResultCache cache({
        .capacity = 16,
        .minimumRegionInstructions = 8,
        .maximumLiveInRegisters = 1,
        .maximumLiveOutRegisters = 1,
    });

    XECMachineState first{};
    first.registers[0] = 9;
    assert(replicated.execute(
        *narrow, memory, first, program.size(), &cache).status ==
        XECStatus::BudgetExhausted);
    const uint64_t liveOutValue = first.registers[11];
    auto stats = cache.snapshot();
    assert(stats.misses == 1 && stats.hits == 0);

    XECMachineState second{};
    second.registers[0] = 9;
    assert(replicated.execute(
        *narrow, memory, second, program.size(), &cache).status ==
        XECStatus::BudgetExhausted);
    assert(second.registers[11] == liveOutValue);
    stats = cache.snapshot();
    assert(stats.misses == 1 && stats.hits == 1);

    return 0;
}
