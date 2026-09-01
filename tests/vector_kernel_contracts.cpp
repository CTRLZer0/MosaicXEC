/* MosaicXEC dispatchless/SIMD execution contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <mosaic/exec/XECDispatchlessExecutor.h>
#include <mosaic/exec/XECExecutionPlanCache.h>
#include <mosaic/exec/XECReplicatedExecutor.h>
#include <mosaic/exec/XECSIMDExecutor.h>
#include <mosaic/exec/XECWaveKernelPlan.h>

using namespace mosaic::exec;

namespace {
XIRInstruction op(XIROpcode code, uint32_t dst = 0, uint32_t s0 = 0,
                  uint32_t s1 = 0, uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), dst, s0, s1, imm};
}

std::vector<XIRInstruction> makeParallelWaves() {
    constexpr std::array opcodes = {
        XIROpcode::Add, XIROpcode::BitXor, XIROpcode::Subtract,
        XIROpcode::BitAnd, XIROpcode::BitOr, XIROpcode::ShiftLeft,
        XIROpcode::ShiftRight, XIROpcode::Add,
    };
    std::vector<XIRInstruction> program;
    program.reserve(256);
    for (uint32_t wave = 0; wave < 16; ++wave) {
        const uint32_t sourceBase = (wave & 1U) == 0 ? 0U : 16U;
        const uint32_t destinationBase = sourceBase == 0 ? 16U : 0U;
        const XIROpcode opcode = opcodes[wave % opcodes.size()];
        for (uint32_t lane = 0; lane < 16; ++lane) {
            program.push_back(op(
                opcode,
                destinationBase + lane,
                sourceBase + lane,
                sourceBase + ((lane + 1U) & 15U)));
        }
    }
    return program;
}

std::vector<XIRInstruction> makeSerialChain() {
    std::vector<XIRInstruction> program;
    program.reserve(64);
    for (uint32_t i = 0; i < 8; ++i) {
        program.push_back(op(XIROpcode::Add, 2, 0, 1));
        program.push_back(op(XIROpcode::BitXor, 3, 2, 1));
        program.push_back(op(XIROpcode::ShiftLeft, 4, 3, 1));
        program.push_back(op(XIROpcode::BitOr, 5, 4, 2));
        program.push_back(op(XIROpcode::Subtract, 6, 5, 1));
        program.push_back(op(XIROpcode::BitAnd, 7, 6, 0));
        program.push_back(op(XIROpcode::Add, 0, 7, 2));
        program.push_back(op(XIROpcode::BitXor, 1, 1, 0));
    }
    return program;
}

void assertStateContract(const XECMachineState& actual,
                         const XECMachineState& expected,
                         uint32_t observableMask) {
    assert(actual.programCounter == expected.programCounter);
    assert(actual.steps == expected.steps);
    assert(actual.predicate == expected.predicate);
    for (uint32_t index = 0; index < 32; ++index) {
        const uint32_t bit = uint32_t{1} << index;
        if ((observableMask & bit) != 0)
            assert(actual.registers[index] == expected.registers[index]);
    }
}
}  // namespace

int main() {
    XECExecutionPlanCache plans;
    std::array<std::byte, 1> memory{};
    std::string diagnostic;
    bool hit = false;

    // Sixteen same-op instructions per dependency wave. The shared dataflow
    // planner should reduce 256 per-XIR opcode decisions to sixteen groups and
    // expose every operation as a legal 64x2 SIMD pair candidate.
    const auto parallelProgram = makeParallelWaves();
    constexpr uint32_t parallelLiveOut = 0x0000ffffU;
    std::shared_ptr<const XECCompiledProgram> parallelCompiled;
    assert(plans.getOrCompile(
        parallelProgram, parallelCompiled, hit, diagnostic,
        {.boundaryLiveRegisterMask = parallelLiveOut}));
    assert(parallelCompiled && parallelCompiled->regions.size() == 1);
    assert(parallelCompiled->fastOperations.size() == parallelProgram.size());

    XECWaveKernelPlan wavePlan;
    assert(buildXECWaveKernelPlan(*parallelCompiled, wavePlan, diagnostic));
    assert(wavePlan.regions.size() == 1);
    assert(wavePlan.regions[0].maximumParallelWidth == 16);
    assert(wavePlan.regions[0].groupCount == 16);
    assert(wavePlan.regions[0].simdPairOperationCount == parallelProgram.size());

    XECCPUExecutor baseline;
    XECDispatchlessCPUExecutor dispatchless;
    XECSIMDCPUExecutor simd;

    XECMachineState expected{};
    for (uint32_t index = 0; index < 16; ++index)
        expected.registers[index] = 0x100U + index * 17U;
    assert(baseline.execute(
        *parallelCompiled, memory, expected, parallelProgram.size()).status ==
        XECStatus::BudgetExhausted);

    XECMachineState dispatchlessState{};
    for (uint32_t index = 0; index < 16; ++index)
        dispatchlessState.registers[index] = 0x100U + index * 17U;
    assert(dispatchless.execute(
        *parallelCompiled, wavePlan, memory, dispatchlessState,
        parallelProgram.size()).status == XECStatus::BudgetExhausted);
    assertStateContract(dispatchlessState, expected, parallelLiveOut);

    XECMachineState simdState{};
    for (uint32_t index = 0; index < 16; ++index)
        simdState.registers[index] = 0x100U + index * 17U;
    assert(simd.execute(
        *parallelCompiled, wavePlan, memory, simdState,
        parallelProgram.size()).status == XECStatus::BudgetExhausted);
    assertStateContract(simdState, expected, parallelLiveOut);

    // Partial budgets deliberately stay on the mature replicated fallback.
    XECReplicatedCPUExecutor replicated;
    XECMachineState partialExpected{};
    XECMachineState partialActual{};
    for (uint32_t index = 0; index < 16; ++index) {
        partialExpected.registers[index] = 0x100U + index * 17U;
        partialActual.registers[index] = partialExpected.registers[index];
    }
    (void)replicated.execute(*parallelCompiled, memory, partialExpected, 31);
    (void)dispatchless.execute(
        *parallelCompiled, wavePlan, memory, partialActual, 31);
    for (uint32_t index = 0; index < 32; ++index)
        assert(partialActual.registers[index] == partialExpected.registers[index]);
    assert(partialActual.programCounter == partialExpected.programCounter);
    assert(partialActual.steps == partialExpected.steps);

    // Inter-context SIMD must remain correct even for a fully serial dependency
    // chain: each lane is an independent execution context with different input.
    const auto serialProgram = makeSerialChain();
    constexpr uint32_t serialLiveOut = (uint32_t{1} << 0) | (uint32_t{1} << 1);
    std::shared_ptr<const XECCompiledProgram> serialCompiled;
    assert(plans.getOrCompile(
        serialProgram, serialCompiled, hit, diagnostic,
        {.boundaryLiveRegisterMask = serialLiveOut}));
    assert(serialCompiled && serialCompiled->regions.size() == 1);

    XECMachineState firstExpected{};
    firstExpected.registers[0] = 3;
    firstExpected.registers[1] = 5;
    XECMachineState secondExpected{};
    secondExpected.registers[0] = 11;
    secondExpected.registers[1] = 19;
    assert(replicated.execute(
        *serialCompiled, memory, firstExpected, serialProgram.size()).status ==
        XECStatus::BudgetExhausted);
    assert(replicated.execute(
        *serialCompiled, memory, secondExpected, serialProgram.size()).status ==
        XECStatus::BudgetExhausted);

    XECMachineState firstActual{};
    firstActual.registers[0] = 3;
    firstActual.registers[1] = 5;
    XECMachineState secondActual{};
    secondActual.registers[0] = 11;
    secondActual.registers[1] = 19;
    const auto pairResult = simd.executePair(
        *serialCompiled, memory, firstActual, secondActual, serialProgram.size());
    assert(pairResult.first.status == XECStatus::BudgetExhausted);
    assert(pairResult.second.status == XECStatus::BudgetExhausted);
    assertStateContract(firstActual, firstExpected, serialLiveOut);
    assertStateContract(secondActual, secondExpected, serialLiveOut);
#if defined(__aarch64__) && defined(__ARM_NEON)
    assert(pairResult.backend == XECVectorBackend::NEON128);
    assert(pairResult.vectorizedInstructionsPerContext == serialProgram.size());
#else
    assert(pairResult.backend == XECVectorBackend::Scalar);
#endif

    return 0;
}
