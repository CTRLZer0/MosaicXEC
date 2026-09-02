/* MosaicXEC canonical macro-lane contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <mosaic/exec/XECCanonicalAOTExecutor.h>
#include <mosaic/exec/XECCanonicalKernelPlan.h>
#include <mosaic/exec/XECCanonicalMacroLane.h>
#include <mosaic/exec/XECExecutionPlanCache.h>
#include <mosaic/exec/XECReplicatedExecutor.h>
#include <mosaic/exec/XECVectorBackend.h>

using namespace mosaic::exec;

namespace {
using Contexts = std::array<std::array<XECMachineState, 8>, 4>;
using Packed = std::array<XECVectorBatchState, 4>;
using Submissions = std::array<XECCanonicalMacroLaneSubmission, 4>;

XIRInstruction op(XIROpcode code, uint32_t d, uint32_t a, uint32_t b) {
    return {static_cast<uint32_t>(code), d, a, b, 0};
}

std::vector<XIRInstruction> makeRecurrence() {
    std::vector<XIRInstruction> program;
    program.reserve(256);
    for (uint32_t i = 0; i < 32; ++i) {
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

void prepareContexts(const XECCompiledProgram& program,
                     std::span<std::byte> memory,
                     uint64_t epochSalt,
                     Contexts& initial,
                     Contexts& expected,
                     Packed& packed) {
    XECReplicatedCPUExecutor replicated;
    for (uint32_t macro = 0; macro < 4; ++macro) {
        for (uint32_t lane = 0; lane < 8; ++lane) {
            XECMachineState state{};
            const uint64_t seed =
                1U + epochSalt * 131U + macro * 97U + lane * 17U;
            state.registers[0] = 13U + seed * 0x10001U;
            state.registers[1] = 31U + seed * 0x20003U;
            initial[macro][lane] = state;
            expected[macro][lane] = state;
            assert(replicated.execute(
                program, memory, expected[macro][lane], program.instructions.size()).status ==
                XECStatus::BudgetExhausted);
        }
        assert(packXECVectorBatchState(initial[macro], packed[macro]));
        assert(packed[macro].contextCount == 8);
    }
}

Submissions submissionsFor(Packed& packed) {
    Submissions submissions{};
    for (uint32_t macro = 0; macro < 4; ++macro)
        submissions[macro] = {.states = &packed[macro], .stateCount = 1};
    return submissions;
}

void verifyLane(const XECCanonicalMacroLaneResult& laneResult,
                const XECCompiledProgram& program,
                const std::array<XECMachineState, 8>& expected,
                const XECVectorBatchState& packed) {
    assert(laneResult.succeeded);
    assert(laneResult.completedBatches == 1);
    assert(laneResult.contexts == 8);
    assert(laneResult.dynamicInstructions == 8U * program.instructions.size());
    assert(laneResult.usedVectorBackend);
    assert(laneResult.vectorBatches == 1);

    std::array<XECMachineState, 8> actual{};
    assert(unpackXECVectorBatchState(packed, actual));
    for (uint32_t lane = 0; lane < 8; ++lane) {
        assert(actual[lane].registers[0] == expected[lane].registers[0]);
        assert(actual[lane].registers[1] == expected[lane].registers[1]);
        assert(actual[lane].programCounter == expected[lane].programCounter);
        assert(actual[lane].steps == expected[lane].steps);
        assert(actual[lane].status == expected[lane].status);
    }
}

void verifyDispatchWidth(const XECCanonicalMacroLaneDispatchResult& result,
                         uint32_t width,
                         const XECCompiledProgram& program,
                         const Contexts& expected,
                         const Packed& packed) {
    assert(width >= 1 && width <= 4);
    assert(result.succeeded());
    assert(result.activeMacroLanes == width);
    assert(result.contexts == static_cast<uint64_t>(width) * 8U);
    assert(result.dynamicInstructions ==
           static_cast<uint64_t>(width) * 8U * program.instructions.size());

    for (uint32_t macro = 0; macro < width; ++macro)
        verifyLane(result.lanes[macro], program, expected[macro], packed[macro]);
}

void runFreshPoolFirstDispatch(const XECCompiledProgram& program,
                               const XECCanonicalKernelPlan& canonical,
                               const XECCanonicalAOTPlan& aot,
                               std::span<std::byte> memory,
                               XECCanonicalMacroLaneWaitMode waitMode,
                               uint64_t salt) {
    Contexts initial{};
    Contexts expected{};
    Packed packed{};
    prepareContexts(program, memory, salt, initial, expected, packed);
    auto submissions = submissionsFor(packed);

    XECCanonicalMacroLanePool pool({.waitMode = waitMode});
    assert(pool.workerCount() == 4);
    assert(pool.persistentWorkerCount() == 3);
    assert(pool.firstLaneRunsInline());

    const auto inlineOnly = pool.execute(
        program, canonical, aot, memory,
        std::span<const XECCanonicalMacroLaneSubmission>(submissions.data(), 1),
        program.instructions.size());
    verifyDispatchWidth(inlineOnly, 1, program, expected, packed);

    prepareContexts(program, memory, salt + 1U, initial, expected, packed);
    submissions = submissionsFor(packed);
    const auto result = pool.execute(
        program, canonical, aot, memory, submissions, program.instructions.size());
    verifyDispatchWidth(result, 4, program, expected, packed);
}
}

int main() {
    const auto capabilities = xecVectorCapabilities();
    if (capabilities.backend != XECVectorBackend::NEON128 || capabilities.lanes64 != 2)
        return 0;  // Multi-macro-lane vector execution is an AArch64/NEON contract.

    const auto source = makeRecurrence();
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
    XECCanonicalAOTPlan aot;
    assert(buildXECCanonicalKernelPlan(*program, canonical, diagnostic));
    assert(buildXECCanonicalAOTPlan(*program, canonical, aot, diagnostic));
    assert(aot.enabledRegions == 1);
    assert(aot.coveredOperations == source.size());

    std::array<std::byte, 1> memoryStorage{};
    std::span<std::byte> memory(memoryStorage);

    for (uint64_t iteration = 0; iteration < 4; ++iteration) {
        runFreshPoolFirstDispatch(
            *program, canonical, aot, memory,
            XECCanonicalMacroLaneWaitMode::Park, 100U + iteration * 2U);
        runFreshPoolFirstDispatch(
            *program, canonical, aot, memory,
            XECCanonicalMacroLaneWaitMode::Spin, 200U + iteration * 2U);
    }

    // Repeated x4 epochs keep exercising cache hits and full peer quiescence.
    XECCanonicalMacroLanePool pool;
    assert(pool.persistentWorkerCount() == 3);
    Contexts initial{};
    Contexts expected{};
    Packed packed{};
    for (uint64_t epoch = 0; epoch < 32; ++epoch) {
        prepareContexts(*program, memory, 1000U + epoch, initial, expected, packed);
        auto submissions = submissionsFor(packed);
        const auto result = pool.execute(
            *program, canonical, aot, memory, submissions, source.size());
        verifyDispatchWidth(result, 4, *program, expected, packed);
    }

    // Width-transition regression for per-worker epochs and active-only spin.
    // The same Spin pool repeatedly parks/reactivates peers while reusing the
    // exact prepared canonical path from its bounded admission cache.
    XECCanonicalMacroLanePool adaptivePool({
        .waitMode = XECCanonicalMacroLaneWaitMode::Spin,
    });
    constexpr std::array<uint32_t, 12> widths = {
        1, 2, 3, 4, 2, 1, 4, 3, 2, 4, 1, 2,
    };
    for (uint64_t step = 0; step < widths.size(); ++step) {
        const uint32_t width = widths[step];
        prepareContexts(*program, memory, 5000U + step, initial, expected, packed);
        auto submissions = submissionsFor(packed);
        const auto result = adaptivePool.execute(
            *program, canonical, aot, memory,
            std::span<const XECCanonicalMacroLaneSubmission>(
                submissions.data(), width),
            source.size());
        verifyDispatchWidth(result, width, *program, expected, packed);
    }

    // Adaptive topology must be consumable without rebuilding the persistent
    // pool. The default remains Vector4 while an individual dispatch can switch
    // to the measured 3V+2S topology and then return to the default.
    assert(adaptivePool.x8Mode() == XECCanonicalAOTX8Mode::Vector4);
    prepareContexts(*program, memory, 7000U, initial, expected, packed);
    auto topologySubmissions = submissionsFor(packed);
    const auto hybridDispatch = adaptivePool.execute(
        *program, canonical, aot, memory,
        std::span<const XECCanonicalMacroLaneSubmission>(
            topologySubmissions.data(), 3),
        source.size(), XECCanonicalAOTX8Mode::HybridVector3Scalar2);
    verifyDispatchWidth(hybridDispatch, 3, *program, expected, packed);
    assert(adaptivePool.x8Mode() == XECCanonicalAOTX8Mode::Vector4);

    prepareContexts(*program, memory, 7001U, initial, expected, packed);
    topologySubmissions = submissionsFor(packed);
    const auto backToDefault = adaptivePool.execute(
        *program, canonical, aot, memory,
        std::span<const XECCanonicalMacroLaneSubmission>(
            topologySubmissions.data(), 3),
        source.size());
    verifyDispatchWidth(backToDefault, 3, *program, expected, packed);

    prepareContexts(*program, memory, 9999U, initial, expected, packed);
    auto submissions = submissionsFor(packed);
    const auto rejected = pool.execute(
        *program, canonical, aot, memory, submissions, 17);
    assert(rejected.status == XECCanonicalMacroLaneDispatchStatus::NonCanonicalWork);

    return 0;
}
