/* MosaicXEC persistent packed SIMD contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <mosaic/exec/XECExecutionPlanCache.h>
#include <mosaic/exec/XECReplicatedExecutor.h>
#include <mosaic/exec/XECSIMDExecutor.h>
#include <mosaic/exec/XECVectorState.h>

using namespace mosaic::exec;

namespace {
XIRInstruction op(XIROpcode code, uint32_t dst = 0, uint32_t s0 = 0,
                  uint32_t s1 = 0, uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), dst, s0, s1, imm};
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

void assertSame(const XECMachineState& actual,
                const XECMachineState& expected) {
    assert(actual.programCounter == expected.programCounter);
    assert(actual.steps == expected.steps);
    assert(actual.predicate == expected.predicate);
    assert(actual.status == expected.status);
    for (uint32_t index = 0; index < 32; ++index)
        assert(actual.registers[index] == expected.registers[index]);
}

void assertLiveOutSame(const XECMachineState& actual,
                       const XECMachineState& expected,
                       uint32_t liveOut) {
    assert(actual.programCounter == expected.programCounter);
    assert(actual.steps == expected.steps);
    assert(actual.predicate == expected.predicate);
    assert(actual.status == expected.status);
    for (uint32_t index = 0; index < 32; ++index) {
        if ((liveOut & (uint32_t{1} << index)) != 0)
            assert(actual.registers[index] == expected.registers[index]);
    }
}
}

int main() {
    // Packing itself is a lossless control-plane operation.
    XECMachineState originalFirst{};
    XECMachineState originalSecond{};
    for (uint32_t index = 0; index < 32; ++index) {
        originalFirst.registers[index] = 0x1000U + index * 3U;
        originalSecond.registers[index] = 0x9000U + index * 11U;
    }
    originalFirst.programCounter = 7;
    originalSecond.programCounter = 7;
    originalFirst.steps = 101;
    originalSecond.steps = 203;
    originalFirst.predicate = 1;
    originalSecond.predicate = 0;

    XECVectorMachineState2 packed{};
    packXECVectorState2(originalFirst, originalSecond, packed);
    assert(packed.lockstep());
    XECMachineState roundTripFirst{};
    XECMachineState roundTripSecond{};
    unpackXECVectorState2(packed, roundTripFirst, roundTripSecond);
    assertSame(roundTripFirst, originalFirst);
    assertSame(roundTripSecond, originalSecond);

    const auto program = makeSerialChain();
    constexpr uint32_t liveOut = (uint32_t{1} << 0) | (uint32_t{1} << 1);
    XECExecutionPlanCache plans;
    std::shared_ptr<const XECCompiledProgram> compiled;
    std::string diagnostic;
    bool hit = false;
    assert(plans.getOrCompile(
        program, compiled, hit, diagnostic,
        {.boundaryLiveRegisterMask = liveOut}));
    assert(compiled && compiled->regions.size() == 1);

    XECReplicatedCPUExecutor replicated;
    std::array<std::byte, 1> memory{};
    XECMachineState expectedFirst{};
    expectedFirst.registers[0] = 3;
    expectedFirst.registers[1] = 5;
    XECMachineState expectedSecond{};
    expectedSecond.registers[0] = 11;
    expectedSecond.registers[1] = 19;
    assert(replicated.execute(
        *compiled, memory, expectedFirst, program.size()).status ==
        XECStatus::BudgetExhausted);
    assert(replicated.execute(
        *compiled, memory, expectedSecond, program.size()).status ==
        XECStatus::BudgetExhausted);

    XECMachineState first{};
    first.registers[0] = 3;
    first.registers[1] = 5;
    XECMachineState second{};
    second.registers[0] = 11;
    second.registers[1] = 19;
    packXECVectorState2(first, second, packed);

    XECSIMDCPUExecutor simd;
    const auto result = simd.executePackedPair(
        *compiled, memory, packed, program.size());
    unpackXECVectorState2(packed, first, second);
    assertLiveOutSame(first, expectedFirst, liveOut);
    assertLiveOutSame(second, expectedSecond, liveOut);
    assert(result.status[0] == XECStatus::BudgetExhausted);
    assert(result.status[1] == XECStatus::BudgetExhausted);
#if defined(__aarch64__) && defined(__ARM_NEON)
    assert(result.backend == XECVectorBackend::NEON128);
    assert(result.vectorizedInstructionsPerContext == program.size());
#else
    assert(result.backend == XECVectorBackend::Scalar);
#endif

    return 0;
}
