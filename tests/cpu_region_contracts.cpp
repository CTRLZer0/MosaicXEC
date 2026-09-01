/* MosaicXEC fused CPU region contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <mosaic/exec/XECExecutor.h>

using namespace mosaic::exec;

namespace {
XIRInstruction op(XIROpcode code, uint32_t dst = 0, uint32_t s0 = 0,
                  uint32_t s1 = 0, uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), dst, s0, s1, imm};
}
}

int main() {
    std::string diagnostic;
    XECCPUExecutor executor;
    std::array<std::byte, 1> memory{};

    // The benchmark-style constant ALU stream is semantically reducible to its
    // final register state. XEC should consume all 256 XIR instructions through
    // one constant region rather than repeatedly dispatching dead pure work.
    std::vector<XIRInstruction> constantProgram;
    constantProgram.reserve(256);
    for (size_t i = 0; i < 32; ++i) {
        constantProgram.push_back(op(XIROpcode::MoveImmediate, 0, 0, 0, 0x1234 + i));
        constantProgram.push_back(op(XIROpcode::MoveImmediate, 1, 0, 0, 0x0101));
        constantProgram.push_back(op(XIROpcode::Add, 2, 0, 1));
        constantProgram.push_back(op(XIROpcode::BitXor, 3, 2, 1));
        constantProgram.push_back(op(XIROpcode::ShiftLeft, 4, 3, 1));
        constantProgram.push_back(op(XIROpcode::BitOr, 5, 4, 2));
        constantProgram.push_back(op(XIROpcode::Subtract, 6, 5, 1));
        constantProgram.push_back(op(XIROpcode::BitAnd, 7, 6, 0));
    }

    XECCompiledProgram constantCompiled;
    assert(XECCompiler::compile(constantProgram, constantCompiled, diagnostic));
    assert(diagnostic.empty());
    assert(constantCompiled.fusedRegionCount == 1);
    assert(constantCompiled.constantRegionCount == 1);
    assert(constantCompiled.fusedInstructionCount == constantProgram.size());
    assert(constantCompiled.regions.size() == 1);
    assert(constantCompiled.regions[0].instructionCount == 256);
    assert(constantCompiled.regions[0].patchCount <= 8);

    XECMachineState constantState{};
    const auto constantResult = executor.execute(
        constantCompiled, memory, constantState, constantProgram.size());
    assert(constantResult.status == XECStatus::BudgetExhausted);
    assert(constantState.steps == constantProgram.size());
    assert(constantState.programCounter == constantProgram.size());

    // Verify the collapsed result against the obvious final iteration.
    const uint64_t r0 = 0x1234 + 31;
    const uint64_t r1 = 0x0101;
    const uint64_t r2 = r0 + r1;
    const uint64_t r3 = r2 ^ r1;
    const uint64_t r4 = r3 << (r1 & 63U);
    const uint64_t r5 = r4 | r2;
    const uint64_t r6 = r5 - r1;
    const uint64_t r7 = r6 & r0;
    assert(constantState.registers[0] == r0);
    assert(constantState.registers[1] == r1);
    assert(constantState.registers[2] == r2);
    assert(constantState.registers[3] == r3);
    assert(constantState.registers[4] == r4);
    assert(constantState.registers[5] == r5);
    assert(constantState.registers[6] == r6);
    assert(constantState.registers[7] == r7);

    // A partial budget must never skip unexecuted XIR. If the whole fused region
    // cannot fit, execution falls back to ordinary instruction granularity.
    XECMachineState partialState{};
    const auto partialResult = executor.execute(
        constantCompiled, memory, partialState, 128);
    assert(partialResult.status == XECStatus::BudgetExhausted);
    assert(partialState.steps == 128);
    assert(partialState.programCounter == 128);

    // Dynamic straight-line work cannot collapse to constants, but it can still
    // run through one predecoded region with validation/bookkeeping hoisted out.
    const std::array dynamicProgram = {
        op(XIROpcode::Move, 1, 0),
        op(XIROpcode::Add, 2, 1, 0),
        op(XIROpcode::BitXor, 3, 2, 0),
        op(XIROpcode::ShiftRight, 4, 3, 0),
        op(XIROpcode::BitOr, 5, 4, 2),
        op(XIROpcode::Subtract, 6, 5, 0),
        op(XIROpcode::BitAnd, 7, 6, 3),
        op(XIROpcode::Add, 8, 7, 1),
    };
    XECCompiledProgram dynamicCompiled;
    assert(XECCompiler::compile(dynamicProgram, dynamicCompiled, diagnostic));
    assert(dynamicCompiled.fusedRegionCount == 1);
    assert(dynamicCompiled.constantRegionCount == 0);
    assert(dynamicCompiled.fastOperations.size() == dynamicProgram.size());

    XECMachineState dynamicState{};
    dynamicState.registers[0] = 3;
    const auto dynamicResult = executor.execute(
        dynamicCompiled, memory, dynamicState, dynamicProgram.size());
    assert(dynamicResult.status == XECStatus::BudgetExhausted);
    assert(dynamicState.steps == dynamicProgram.size());
    assert(dynamicState.programCounter == dynamicProgram.size());
    assert(dynamicState.registers[1] == 3);
    assert(dynamicState.registers[2] == 6);
    assert(dynamicState.registers[3] == 5);
    assert(dynamicState.registers[4] == 0); // 5 >> 3
    assert(dynamicState.registers[5] == 6);
    assert(dynamicState.registers[6] == 3);
    assert(dynamicState.registers[7] == 1);
    assert(dynamicState.registers[8] == 4);

    // Validation is a compile-time contract for all fast regions.
    const std::array invalidProgram = {
        op(XIROpcode::MoveImmediate, 40, 0, 0, 1),
    };
    XECCompiledProgram rejected;
    assert(!XECCompiler::compile(invalidProgram, rejected, diagnostic));
    assert(!diagnostic.empty());

    return 0;
}
