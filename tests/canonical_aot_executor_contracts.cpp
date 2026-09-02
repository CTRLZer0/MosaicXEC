/* MosaicXEC canonical AOT executor contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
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

    // Partial budgets must preserve the ordinary instruction-granularity path.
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

    // Persistent pair state must remain semantically identical for distinct lanes.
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

    // The scalable SoA batch must preserve eight independent contexts. On NEON
    // this executes as four interleaved vectors; on other hosts it may use the
    // scalar compatibility path while preserving identical semantics.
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
    assert(batchResult.kernelCoveredInstructionsPerContext == source.size());
    for (uint32_t lane = 0; lane < batchActual.size(); ++lane) {
        assert(batchResult.status[lane] == XECStatus::BudgetExhausted);
        assert(batchActual[lane].registers[0] == batchExpected[lane].registers[0]);
        assert(batchActual[lane].registers[1] == batchExpected[lane].registers[1]);
        assert(batchActual[lane].programCounter == batchExpected[lane].programCounter);
        assert(batchActual[lane].steps == batchExpected[lane].steps);
    }

    return 0;
}
