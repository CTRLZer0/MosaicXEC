/* MosaicXEC prepared execution-engine contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <mosaic/exec/XECExecutionEngine.h>
#include <mosaic/exec/XECReplicatedExecutor.h>

using namespace mosaic::exec;

namespace {
XIRInstruction op(XIROpcode code, uint32_t d = 0, uint32_t a = 0,
                  uint32_t b = 0, uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), d, a, b, imm};
}

void appendRecurrence(std::vector<XIRInstruction>& program, uint32_t repeats) {
    for (uint32_t i = 0; i < repeats; ++i) {
        program.push_back(op(XIROpcode::Add, 2, 0, 1));
        program.push_back(op(XIROpcode::BitXor, 3, 2, 1));
        program.push_back(op(XIROpcode::ShiftLeft, 4, 3, 1));
        program.push_back(op(XIROpcode::BitOr, 5, 4, 2));
        program.push_back(op(XIROpcode::Subtract, 6, 5, 1));
        program.push_back(op(XIROpcode::BitAnd, 7, 6, 0));
        program.push_back(op(XIROpcode::Add, 0, 7, 2));
        program.push_back(op(XIROpcode::BitXor, 1, 1, 0));
    }
}
}

int main() {
    std::vector<XIRInstruction> source;
    appendRecurrence(source, 4);
    // One guest-visible memory operation splits two otherwise canonical regions.
    source.push_back(op(XIROpcode::Store64, 0, 8, 0, 0));
    appendRecurrence(source, 4);

    constexpr uint32_t liveOut =
        (uint32_t{1} << 0) | (uint32_t{1} << 1) | (uint32_t{1} << 8);
    XECExecutionEngine engine;
    XECPreparedProgram prepared;
    std::string diagnostic;
    assert(engine.prepare(
        source, prepared, diagnostic,
        {.boundaryLiveRegisterMask = liveOut,
         .enableCanonicalAOT = true,
         .enableDispatchlessWaves = true,
         .fallbackSliceInstructions = 8}));
    assert(prepared.valid());
    assert(prepared.stats().canonicalEnabledRegions == 2);
    assert(prepared.stats().canonicalCoveredOperations == 64);

    std::array<std::byte, 8> expectedMemory{};
    std::array<std::byte, 8> actualMemory{};
    XECReplicatedCPUExecutor replicated;

    XECMachineState expected{};
    expected.registers[0] = 0x123456789ULL;
    expected.registers[1] = 0xfedcba987ULL;
    expected.registers[8] = 0;
    assert(replicated.execute(
        *prepared.compiled(), expectedMemory, expected, source.size()).status ==
        XECStatus::BudgetExhausted);

    XECMachineState actual{};
    actual.registers[0] = 0x123456789ULL;
    actual.registers[1] = 0xfedcba987ULL;
    actual.registers[8] = 0;
    XECPreparedExecutionTelemetry telemetry;
    const auto result = engine.execute(
        prepared, actualMemory, actual, source.size(), &telemetry);
    assert(result.status == XECStatus::BudgetExhausted);
    assert(actual.registers[0] == expected.registers[0]);
    assert(actual.registers[1] == expected.registers[1]);
    assert(actual.programCounter == expected.programCounter);
    assert(actual.steps == expected.steps);
    assert(std::memcmp(actualMemory.data(), expectedMemory.data(), expectedMemory.size()) == 0);

    assert(telemetry.tier == XECPreparedExecutionTier::Hybrid);
    assert(telemetry.canonicalEntries == 2);
    assert(telemetry.canonicalInstructions == 64);
    assert(telemetry.fallbackInstructions == 1);
    assert(telemetry.fallbackSegments == 1);

    // The facade must remain correct when all experimental fast paths are disabled.
    XECPreparedProgram conservative;
    assert(engine.prepare(
        source, conservative, diagnostic,
        {.boundaryLiveRegisterMask = liveOut,
         .enableCanonicalAOT = false,
         .enableDispatchlessWaves = false,
         .fallbackSliceInstructions = 0}));
    XECMachineState conservativeState{};
    conservativeState.registers[0] = 0x123456789ULL;
    conservativeState.registers[1] = 0xfedcba987ULL;
    conservativeState.registers[8] = 0;
    std::array<std::byte, 8> conservativeMemory{};
    assert(engine.execute(
        conservative, conservativeMemory, conservativeState, source.size()).status ==
        XECStatus::BudgetExhausted);
    assert(conservativeState.registers[0] == expected.registers[0]);
    assert(conservativeState.registers[1] == expected.registers[1]);
    assert(std::memcmp(
        conservativeMemory.data(), expectedMemory.data(), expectedMemory.size()) == 0);

    return 0;
}
