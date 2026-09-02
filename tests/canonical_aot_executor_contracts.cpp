/* MosaicXEC canonical AOT executor contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <mosaic/exec/XECCanonicalAOTExecutor.h>
#include <mosaic/exec/XECCanonicalKernelPlan.h>
#include <mosaic/exec/XECExecutionPlanCache.h>
#include <mosaic/exec/XECReplicatedExecutor.h>
#include <mosaic/exec/XECVectorBatchState.h>
#include <mosaic/exec/XECVectorState.h>

using namespace mosaic::exec;

namespace {
XIRInstruction op(XIROpcode code, uint32_t d, uint32_t a, uint32_t b) {
    return {static_cast<uint32_t>(code), d, a, b, 0};
}

std::vector<XIRInstruction> makeRecurrence(uint32_t repeats) {
    std::vector<XIRInstruction> program;
    program.reserve(static_cast<size_t>(repeats) * 8U);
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
    return program;
}
}

int main() {
    const auto source = makeRecurrence(32);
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
    assert(aot.enabledRegions == 1);
    assert(aot.coveredOperations == source.size());
    assert(aot.regions[0].kind == XECCanonicalAOTKernelKind::Recurrence8);
    assert(aot.regions[0].repetitionCount == 32);

    XECCanonicalAOTBatchPath preparedPath;
    assert(buildXECCanonicalAOTBatchPath(
        *program, canonical, aot, 0, source.size(), preparedPath, diagnostic));
    assert(preparedPath.valid());
    assert(preparedPath.startPC() == 0);
    assert(preparedPath.endPC() == source.size());
    assert(preparedPath.instructionBudget() == source.size());
    assert(preparedPath.regionCount() == 1);

    XECCanonicalAOTBatchPath partialPath;
    assert(!buildXECCanonicalAOTBatchPath(
        *program, canonical, aot, 0, 17, partialPath, diagnostic));
    assert(!partialPath.valid());

    std::array<std::byte, 1> memory{};
    XECReplicatedCPUExecutor replicated;
    XECCanonicalAOTCPUExecutor executor;

    XECMachineState expected{};
    expected.registers[0] = 0x123456789ULL;
    expected.registers[1] = 0xfedcba987ULL;
    assert(replicated.execute(*program, memory, expected, source.size()).status ==
           XECStatus::BudgetExhausted);

    XECMachineState actual{};
    actual.registers[0] = 0x123456789ULL;
    actual.registers[1] = 0xfedcba987ULL;
    assert(executor.execute(
        *program, canonical, aot, memory, actual, source.size()).status ==
        XECStatus::BudgetExhausted);
    assert(actual.registers[0] == expected.registers[0]);
    assert(actual.registers[1] == expected.registers[1]);
    assert(actual.programCounter == expected.programCounter);
    assert(actual.steps == expected.steps);

    XECMachineState partialExpected{};
    partialExpected.registers[0] = 11;
    partialExpected.registers[1] = 29;
    (void)replicated.execute(*program, memory, partialExpected, 17);
    XECMachineState partialActual{};
    partialActual.registers[0] = 11;
    partialActual.registers[1] = 29;
    (void)executor.execute(*program, canonical, aot, memory, partialActual, 17);
    assert(partialActual.registers[0] == partialExpected.registers[0]);
    assert(partialActual.registers[1] == partialExpected.registers[1]);
    assert(partialActual.programCounter == partialExpected.programCounter);
    assert(partialActual.steps == partialExpected.steps);

    XECMachineState first{};
    first.registers[0] = 7;
    first.registers[1] = 19;
    XECMachineState second{};
    second.registers[0] = 0x10007U;
    second.registers[1] = 0x20013U;
    XECMachineState firstExpected = first;
    XECMachineState secondExpected = second;
    assert(replicated.execute(*program, memory, firstExpected, source.size()).status ==
           XECStatus::BudgetExhausted);
    assert(replicated.execute(*program, memory, secondExpected, source.size()).status ==
           XECStatus::BudgetExhausted);

    XECVectorMachineState2 packed{};
    packXECVectorState2(first, second, packed);
    const auto packedResult = executor.executePackedPair(
        *program, canonical, aot, memory, packed, source.size());
    XECMachineState firstActual{};
    XECMachineState secondActual{};
    unpackXECVectorState2(packed, firstActual, secondActual);
    assert(packedResult.status[0] == XECStatus::BudgetExhausted);
    assert(packedResult.status[1] == XECStatus::BudgetExhausted);
    assert(firstActual.registers[0] == firstExpected.registers[0]);
    assert(firstActual.registers[1] == firstExpected.registers[1]);
    assert(secondActual.registers[0] == secondExpected.registers[0]);
    assert(secondActual.registers[1] == secondExpected.registers[1]);

    std::array<XECMachineState, 8> batchInput{};
    std::array<XECMachineState, 8> batchExpected{};
    for (uint32_t lane = 0; lane < batchInput.size(); ++lane) {
        batchInput[lane].registers[0] = 13U + lane * 0x10001U;
        batchInput[lane].registers[1] = 31U + lane * 0x20003U;
        batchExpected[lane] = batchInput[lane];
        assert(replicated.execute(
            *program, memory, batchExpected[lane], source.size()).status ==
            XECStatus::BudgetExhausted);
    }

    XECVectorBatchState batch{};
    assert(packXECVectorBatchState(batchInput, batch));
    assert(batch.contextCount == 8);
    assert(batch.lockstep());
    const auto batchResult = executor.executePackedBatch(
        *program, canonical, aot, memory, batch, source.size());
    std::array<XECMachineState, 8> batchActual{};
    assert(unpackXECVectorBatchState(batch, batchActual));
    assert(batchResult.contextCount == 8);
    if (batchResult.backend == XECVectorBackend::NEON128) {
        assert(batchResult.vectorCount == 4);
        assert(batchResult.kernelCoveredInstructionsPerContext == source.size());
    } else {
        assert(batchResult.backend == XECVectorBackend::Scalar);
        assert(batchResult.vectorCount == 0);
        assert(batchResult.kernelCoveredInstructionsPerContext == 0);
    }
    for (uint32_t lane = 0; lane < batchActual.size(); ++lane) {
        assert(batchResult.status[lane] == XECStatus::BudgetExhausted);
        assert(batchActual[lane].registers[0] == batchExpected[lane].registers[0]);
        assert(batchActual[lane].registers[1] == batchExpected[lane].registers[1]);
        assert(batchActual[lane].programCounter == batchExpected[lane].programCounter);
        assert(batchActual[lane].steps == batchExpected[lane].steps);
    }

    // The exact prepared path produces the same x8 state without re-running the
    // generic region admission/fallback machinery. On non-NEON hosts it fails
    // closed rather than falling back.
    XECVectorBatchState preparedBatch{};
    assert(packXECVectorBatchState(batchInput, preparedBatch));
    const auto preparedResult = executor.executePreparedPackedBatch(
        *program, canonical, aot, preparedPath, preparedBatch);
    if (xecVectorCapabilities().backend == XECVectorBackend::NEON128) {
        assert(preparedResult.completed);
        assert(preparedResult.usedVectorBackend());
        assert(preparedResult.contextCount == 8);
        assert(preparedResult.vectorCount == 4);
        assert(preparedResult.kernelCoveredInstructionsPerContext == source.size());
        std::array<XECMachineState, 8> preparedActual{};
        assert(unpackXECVectorBatchState(preparedBatch, preparedActual));
        for (uint32_t lane = 0; lane < preparedActual.size(); ++lane) {
            assert(preparedActual[lane].registers[0] == batchExpected[lane].registers[0]);
            assert(preparedActual[lane].registers[1] == batchExpected[lane].registers[1]);
            assert(preparedActual[lane].programCounter == batchExpected[lane].programCounter);
            assert(preparedActual[lane].steps == batchExpected[lane].steps);
            assert(preparedActual[lane].status == batchExpected[lane].status);
        }
    } else {
        assert(!preparedResult.completed);
    }

    // Divergent lanes are rejected before the first region and the state remains
    // byte-for-byte unchanged; prepared execution can therefore never hide a
    // fallback or partial side effect.
    XECVectorBatchState divergent{};
    assert(packXECVectorBatchState(batchInput, divergent));
    divergent.programCounter[3] = 1;
    const XECVectorBatchState divergentBefore = divergent;
    const auto divergentResult = executor.executePreparedPackedBatch(
        *program, canonical, aot, preparedPath, divergent);
    assert(!divergentResult.completed);
    assert(std::memcmp(&divergent, &divergentBefore, sizeof(divergent)) == 0);

    return 0;
}
