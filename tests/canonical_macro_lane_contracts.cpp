/* MosaicXEC canonical macro-lane contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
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

    std::array<std::array<XECMachineState, 8>, 4> initial{};
    std::array<std::array<XECMachineState, 8>, 4> expected{};
    std::array<XECVectorBatchState, 4> packed{};
    XECReplicatedCPUExecutor replicated;
    std::array<std::byte, 1> memory{};

    for (uint32_t macro = 0; macro < 4; ++macro) {
        for (uint32_t lane = 0; lane < 8; ++lane) {
            const uint64_t seed = 1U + macro * 97U + lane * 17U;
            initial[macro][lane].registers[0] = 13U + seed * 0x10001U;
            initial[macro][lane].registers[1] = 31U + seed * 0x20003U;
            expected[macro][lane] = initial[macro][lane];
            assert(replicated.execute(
                *program, memory, expected[macro][lane], source.size()).status ==
                XECStatus::BudgetExhausted);
        }
        assert(packXECVectorBatchState(initial[macro], packed[macro]));
        assert(packed[macro].contextCount == 8);
    }

    std::array<XECCanonicalMacroLaneSubmission, 4> submissions{};
    for (uint32_t macro = 0; macro < 4; ++macro)
        submissions[macro] = {.states = &packed[macro], .stateCount = 1};

    XECCanonicalMacroLanePool pool;
    const auto result = pool.execute(
        *program, canonical, aot, memory, submissions, source.size());
    assert(result.succeeded());
    assert(result.activeMacroLanes == 4);
    assert(result.contexts == 32);
    assert(result.dynamicInstructions == 32U * source.size());

    for (uint32_t macro = 0; macro < 4; ++macro) {
        assert(result.lanes[macro].succeeded);
        assert(result.lanes[macro].completedBatches == 1);
        assert(result.lanes[macro].contexts == 8);
        assert(result.lanes[macro].dynamicInstructions == 8U * source.size());
        assert(result.lanes[macro].usedVectorBackend);
        assert(result.lanes[macro].vectorBatches == 1);

        std::array<XECMachineState, 8> actual{};
        assert(unpackXECVectorBatchState(packed[macro], actual));
        for (uint32_t lane = 0; lane < 8; ++lane) {
            assert(actual[lane].registers[0] == expected[macro][lane].registers[0]);
            assert(actual[lane].registers[1] == expected[macro][lane].registers[1]);
            assert(actual[lane].programCounter == expected[macro][lane].programCounter);
            assert(actual[lane].steps == expected[macro][lane].steps);
            assert(actual[lane].status == expected[macro][lane].status);
        }
    }

    // A partial budget cannot be admitted into the parallel canonical-only
    // domain because it would require instruction-granularity fallback.
    for (uint32_t macro = 0; macro < 4; ++macro)
        assert(packXECVectorBatchState(initial[macro], packed[macro]));
    const auto rejected = pool.execute(
        *program, canonical, aot, memory, submissions, 17);
    assert(rejected.status == XECCanonicalMacroLaneDispatchStatus::NonCanonicalWork);

    return 0;
}
