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
    const uint32_t traceFastPC = static_cast<uint32_t>(source.size());
    source.push_back(op(XIROpcode::Load64, 9, 8, 0, 0));
    source.push_back(op(XIROpcode::Add, 9, 9, 0));
    source.push_back(op(XIROpcode::Store64, 0, 8, 9, 0));
    source.push_back(op(XIROpcode::CompareEqual, 0, 9, 10));
    source.push_back(op(XIROpcode::BranchIf, 0, 0, 0, source.size() + 1U));
    appendRecurrence(source, 4);

    constexpr uint32_t liveOut =
        (uint32_t{1} << 0) | (uint32_t{1} << 1) | (uint32_t{1} << 8) |
        (uint32_t{1} << 9) | (uint32_t{1} << 10);
    XECExecutionEngine engine;
    XECPreparedProgram prepared;
    std::string diagnostic;
    assert(engine.prepare(
        source, prepared, diagnostic,
        {.boundaryLiveRegisterMask = liveOut,
         .enableCanonicalAOT = true,
         .enableDispatchlessWaves = true,
         .enablePreparedTraceFastPath = true,
         .enableTraceRegisterResidency = true,
         .fallbackSliceInstructions = 8}));
    assert(prepared.valid());
    assert(prepared.stats().canonicalEnabledRegions == 2);
    assert(prepared.stats().canonicalCoveredOperations == 64);
    assert(prepared.stats().traceFastInstructions == 5);
    assert(prepared.stats().preparedTraceSegments == 3);
    assert(prepared.stats().traceResidentRegisterMask == 0x3U);

    std::array<std::byte, 8> expectedMemory{};
    std::array<std::byte, 8> actualMemory{};
    XECReplicatedCPUExecutor replicated;

    XECMachineState expected{};
    expected.registers[0] = 0x123456789ULL;
    expected.registers[1] = 0xfedcba987ULL;
    expected.registers[8] = 0;
    expected.registers[10] = 0xffffffffffffffffULL;
    assert(replicated.execute(
        *prepared.compiled(), expectedMemory, expected, source.size()).status ==
        XECStatus::BudgetExhausted);

    XECMachineState actual{};
    actual.registers[0] = 0x123456789ULL;
    actual.registers[1] = 0xfedcba987ULL;
    actual.registers[8] = 0;
    actual.registers[10] = 0xffffffffffffffffULL;
    XECPreparedExecutionTelemetry telemetry;
    const auto result = engine.execute(
        prepared, actualMemory, actual, source.size(), &telemetry);
    assert(result.status == XECStatus::BudgetExhausted);
    assert(actual.registers[0] == expected.registers[0]);
    assert(actual.registers[1] == expected.registers[1]);
    assert(actual.registers[9] == expected.registers[9]);
    assert(actual.programCounter == expected.programCounter);
    assert(actual.steps == expected.steps);
    assert(actual.predicate == expected.predicate);
    assert(std::memcmp(actualMemory.data(), expectedMemory.data(), expectedMemory.size()) == 0);

    assert(telemetry.tier == XECPreparedExecutionTier::Hybrid);
    assert(telemetry.canonicalEntries == 2);
    assert(telemetry.canonicalInstructions == 64);
    assert(telemetry.traceFastEntries == 1);
    assert(telemetry.traceFastInstructions == 5);
    assert(telemetry.fallbackInstructions == 0);
    assert(telemetry.replicatedInstructions == 0);
    assert(telemetry.dispatchlessInstructions == 0);
    assert(telemetry.residentRegisterMask == 0x3U);
    assert(telemetry.residentFlushes == 1);

    // A memory fault in the prepared five-op segment must reproduce baseline
    // PC/step/status and partial register effects exactly.
    XECMachineState faultExpected{};
    faultExpected.programCounter = traceFastPC;
    faultExpected.registers[8] = 8;
    faultExpected.registers[0] = 7;
    faultExpected.registers[1] = 11;
    XECMachineState faultActual = faultExpected;
    std::array<std::byte, 8> faultExpectedMemory{};
    std::array<std::byte, 8> faultActualMemory{};
    const auto expectedFault = replicated.execute(
        *prepared.compiled(), faultExpectedMemory, faultExpected, 5);
    XECPreparedExecutionTelemetry faultTelemetry;
    const auto actualFault = engine.execute(
        prepared, faultActualMemory, faultActual, 5, &faultTelemetry);
    assert(expectedFault.status == XECStatus::InvalidMemoryAccess);
    assert(actualFault.status == expectedFault.status);
    assert(faultActual.programCounter == faultExpected.programCounter);
    assert(faultActual.steps == faultExpected.steps);
    assert(faultActual.status == faultExpected.status);
    assert(faultActual.registers[9] == faultExpected.registers[9]);
    assert(faultTelemetry.traceFastInstructions == 1);
    assert(faultTelemetry.fallbackInstructions == 0);
    assert(faultTelemetry.residentRegisterMask == 0x3U);
    assert(faultTelemetry.residentFlushes == 0);

    // Taken branch to a one-instruction scalar side exit must materialize
    // resident state, execute only that instruction, then re-enter the following
    // canonical region. The scalar Store64 deliberately breaks the pure region
    // so the expected re-entry boundary is real rather than assumed by the test.
    std::vector<XIRInstruction> sideExitSource;
    appendRecurrence(sideExitSource, 4);                             // 0..31
    sideExitSource.push_back(op(XIROpcode::Load64, 9, 8, 0, 0));   // 32
    sideExitSource.push_back(op(XIROpcode::Add, 9, 9, 0));         // 33
    sideExitSource.push_back(op(XIROpcode::Store64, 0, 8, 9, 0));  // 34
    sideExitSource.push_back(op(XIROpcode::CompareEqual, 0, 9, 9)); // 35 true
    sideExitSource.push_back(op(XIROpcode::BranchIf, 0, 0, 0, 38)); // 36
    sideExitSource.push_back(op(XIROpcode::MoveImmediate, 11, 0, 0, 1)); // 37 skipped
    sideExitSource.push_back(op(XIROpcode::Store64, 0, 8, 0, 0));  // 38 scalar side exit
    appendRecurrence(sideExitSource, 4);                            // 39..

    constexpr uint32_t sideLiveOut = liveOut | (uint32_t{1} << 11);
    XECPreparedProgram sideExitPrepared;
    assert(engine.prepare(
        sideExitSource, sideExitPrepared, diagnostic,
        {.boundaryLiveRegisterMask = sideLiveOut,
         .enableCanonicalAOT = true,
         .enableDispatchlessWaves = true,
         .enablePreparedTraceFastPath = true,
         .enableTraceRegisterResidency = true,
         .fallbackSliceInstructions = 8}));
    XECMachineState sideExpected{};
    sideExpected.registers[0] = 17;
    sideExpected.registers[1] = 29;
    sideExpected.registers[8] = 0;
    XECMachineState sideActual = sideExpected;
    std::array<std::byte, 8> sideExpectedMemory{};
    std::array<std::byte, 8> sideActualMemory{};
    const auto sideRef = replicated.execute(
        *sideExitPrepared.compiled(), sideExpectedMemory, sideExpected,
        sideExitSource.size());
    XECPreparedExecutionTelemetry sideTelemetry;
    const auto sideRun = engine.execute(
        sideExitPrepared, sideActualMemory, sideActual,
        sideExitSource.size(), &sideTelemetry);
    assert(sideRun.status == sideRef.status);
    assert(sideActual.programCounter == sideExpected.programCounter);
    assert(sideActual.steps == sideExpected.steps);
    assert(sideActual.status == sideExpected.status);
    assert(sideActual.registers[0] == sideExpected.registers[0]);
    assert(sideActual.registers[1] == sideExpected.registers[1]);
    assert(sideActual.registers[9] == sideExpected.registers[9]);
    assert(sideActual.registers[11] == 0);
    assert(sideActual.registers[11] == sideExpected.registers[11]);
    assert(std::memcmp(sideActualMemory.data(), sideExpectedMemory.data(), 8) == 0);
    assert(sideTelemetry.canonicalInstructions == 64);
    assert(sideTelemetry.traceFastInstructions == 5);
    assert(sideTelemetry.replicatedInstructions == 1);
    assert(sideTelemetry.fallbackInstructions == 1);
    assert(sideTelemetry.residentRegisterMask == 0x3U);
    assert(sideTelemetry.residentFlushes == 2);

    // The facade must remain correct when all experimental fast paths are disabled.
    XECPreparedProgram conservative;
    assert(engine.prepare(
        source, conservative, diagnostic,
        {.boundaryLiveRegisterMask = liveOut,
         .enableCanonicalAOT = false,
         .enableDispatchlessWaves = false,
         .enablePreparedTraceFastPath = false,
         .enableTraceRegisterResidency = false,
         .fallbackSliceInstructions = 0}));
    XECMachineState conservativeState{};
    conservativeState.registers[0] = 0x123456789ULL;
    conservativeState.registers[1] = 0xfedcba987ULL;
    conservativeState.registers[8] = 0;
    conservativeState.registers[10] = 0xffffffffffffffffULL;
    std::array<std::byte, 8> conservativeMemory{};
    assert(engine.execute(
        conservative, conservativeMemory, conservativeState, source.size()).status ==
        XECStatus::BudgetExhausted);
    assert(conservativeState.registers[0] == expected.registers[0]);
    assert(conservativeState.registers[1] == expected.registers[1]);
    assert(conservativeState.registers[9] == expected.registers[9]);
    assert(std::memcmp(
        conservativeMemory.data(), expectedMemory.data(), expectedMemory.size()) == 0);

    return 0;
}
