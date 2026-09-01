/* MosaicXEC CPU region optimizer contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>

#include <mosaic/exec/XECExecutor.h>
#include <mosaic/exec/XECRegionOptimizer.h>

using namespace mosaic::exec;

namespace {
XIRInstruction op(XIROpcode code, uint32_t dst = 0, uint32_t s0 = 0,
                  uint32_t s1 = 0, uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), dst, s0, s1, imm};
}
}

int main() {
    // The region deliberately mixes dynamic input, an overwritten dead write,
    // a constant expression and a Nop. All architectural registers remain live
    // at the region boundary, so only work provably invisible at that boundary
    // may disappear.
    const std::array program = {
        op(XIROpcode::MoveImmediate, 20, 0, 0, 1),
        op(XIROpcode::MoveImmediate, 20, 0, 0, 2),
        op(XIROpcode::MoveImmediate, 9, 0, 0, 5),
        op(XIROpcode::MoveImmediate, 10, 0, 0, 7),
        op(XIROpcode::Add, 11, 9, 10),
        op(XIROpcode::Move, 1, 0),
        op(XIROpcode::Add, 2, 1, 20),
        op(XIROpcode::Nop),
    };

    std::string diagnostic;
    XECCompiledProgram compiled;
    assert(XECCompiler::compile(program, compiled, diagnostic));
    assert(compiled.fusedRegionCount == 1);
    assert(compiled.constantRegionCount == 0);
    assert(compiled.fastOperations.size() == 7); // compiler already omits Nop

    const XECCompiledProgram baseline = compiled;

    XECRegionOptimizationStats stats;
    assert(optimizeXECCompiledRegions(compiled, stats, diagnostic));
    assert(diagnostic.empty());
    assert(stats.optimizedRegions == 1);
    assert(stats.originalOperations == program.size());
    assert(stats.constantInstructionsFolded >= 1);
    assert(stats.deadInstructionsElided >= 2); // overwritten r20 + Nop
    assert(compiled.foldedInstructionCount == stats.constantInstructionsFolded);
    assert(compiled.elidedInstructionCount == stats.deadInstructionsElided);
    assert(compiled.fastOperations.size() < baseline.fastOperations.size());

    // The constant Add r11 = r9 + r10 must quicken into MoveImmediate 12.
    bool sawFoldedTwelve = false;
    for (const auto& fast : compiled.fastOperations) {
        if (fast.opcode == static_cast<uint8_t>(XIROpcode::MoveImmediate) &&
            fast.destination == 11 && fast.immediate == 12) {
            sawFoldedTwelve = true;
        }
    }
    assert(sawFoldedTwelve);

    std::array<std::byte, 1> memory{};
    XECCPUExecutor executor;
    XECMachineState baselineState{};
    XECMachineState optimizedState{};
    baselineState.registers[0] = 40;
    optimizedState.registers[0] = 40;

    const auto baselineResult = executor.execute(
        baseline, memory, baselineState, program.size());
    const auto optimizedResult = executor.execute(
        compiled, memory, optimizedState, program.size());

    assert(baselineResult.status == XECStatus::BudgetExhausted);
    assert(optimizedResult.status == XECStatus::BudgetExhausted);
    assert(baselineState.programCounter == optimizedState.programCounter);
    assert(baselineState.steps == optimizedState.steps);
    assert(baselineState.predicate == optimizedState.predicate);
    assert(baselineState.status == optimizedState.status);
    for (size_t index = 0; index < 32; ++index)
        assert(baselineState.registers[index] == optimizedState.registers[index]);

    assert(optimizedState.registers[20] == 2);
    assert(optimizedState.registers[11] == 12);
    assert(optimizedState.registers[1] == 40);
    assert(optimizedState.registers[2] == 42);

    // Optimizing again is deterministic: the canonical XIR, not the already
    // shortened fast-op stream, is the source of truth.
    XECRegionOptimizationStats secondStats;
    const size_t optimizedSize = compiled.fastOperations.size();
    assert(optimizeXECCompiledRegions(compiled, secondStats, diagnostic));
    assert(compiled.fastOperations.size() == optimizedSize);
    assert(secondStats.deadInstructionsElided == stats.deadInstructionsElided);
    assert(secondStats.constantInstructionsFolded == stats.constantInstructionsFolded);

    return 0;
}
