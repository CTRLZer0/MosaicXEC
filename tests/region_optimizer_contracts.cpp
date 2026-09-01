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
    // a constant expression and a Nop. With the default live-out contract every
    // architectural XIR register remains observable at the region boundary.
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

    // A frontend that owns the XIR register allocation may explicitly declare
    // only guest-architectural live-outs. This permits temporary registers to
    // disappear while preserving the selected architectural values exactly.
    XECCompiledProgram narrowed;
    assert(XECCompiler::compile(program, narrowed, diagnostic));
    XECRegionOptimizationStats narrowedStats;
    constexpr uint32_t architecturalMask =
        (uint32_t{1} << 2) | (uint32_t{1} << 11) | (uint32_t{1} << 20);
    assert(optimizeXECCompiledRegions(
        narrowed, narrowedStats, diagnostic,
        {.boundaryLiveRegisterMask = architecturalMask}));
    assert(narrowed.fastOperations.size() < compiled.fastOperations.size());

    XECMachineState narrowedState{};
    narrowedState.registers[0] = 40;
    const auto narrowedResult = executor.execute(
        narrowed, memory, narrowedState, program.size());
    assert(narrowedResult.status == XECStatus::BudgetExhausted);
    assert(narrowedState.registers[2] == baselineState.registers[2]);
    assert(narrowedState.registers[11] == baselineState.registers[11]);
    assert(narrowedState.registers[20] == baselineState.registers[20]);

    // Paper-inspired quickening/strength reduction: four dynamic-looking XIR
    // operations can reduce to one architectural Move when constants and
    // algebraic identities sever all temporary dependencies.
    const std::array reducible = {
        op(XIROpcode::MoveImmediate, 9, 0, 0, 0),
        op(XIROpcode::Add, 2, 0, 9),       // r2 = r0 + 0 -> Move r2,r0
        op(XIROpcode::BitXor, 3, 2, 2),    // r3 = r2 ^ r2 -> 0
        op(XIROpcode::BitOr, 4, 3, 0),     // r4 = 0 | r0 -> Move r4,r0
    };
    XECCompiledProgram reduced;
    assert(XECCompiler::compile(reducible, reduced, diagnostic));
    assert(reduced.fusedRegionCount == 1);
    assert(reduced.constantRegionCount == 0);
    XECRegionOptimizationStats reducedStats;
    assert(optimizeXECCompiledRegions(
        reduced, reducedStats, diagnostic,
        {.boundaryLiveRegisterMask = uint32_t{1} << 4}));
    assert(reduced.fastOperations.size() == 1);
    assert(reduced.fastOperations[0].opcode == static_cast<uint8_t>(XIROpcode::Move));
    assert(reduced.fastOperations[0].destination == 4);
    assert(reduced.fastOperations[0].source0 == 0);
    assert(reducedStats.constantInstructionsFolded >= 3);
    assert(reducedStats.deadInstructionsElided >= 3);

    XECMachineState reducedState{};
    reducedState.registers[0] = 0x123456789abcdef0ULL;
    const auto reducedResult = executor.execute(
        reduced, memory, reducedState, reducible.size());
    assert(reducedResult.status == XECStatus::BudgetExhausted);
    assert(reducedState.registers[4] == 0x123456789abcdef0ULL);
    assert(reducedState.steps == reducible.size());

    return 0;
}
