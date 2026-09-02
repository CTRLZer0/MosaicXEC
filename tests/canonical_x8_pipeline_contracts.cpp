/*
 * MosaicXEC — canonical x8 pipeline contracts
 * Copyright (C) 2026 Mosaic contributors.
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <cassert>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <mosaic/exec/XECCanonicalAOTExecutor.h>
#include <mosaic/exec/XECCanonicalKernelPlan.h>
#include <mosaic/exec/XECExecutionPlanCache.h>

namespace {
using namespace mosaic::exec;

constexpr uint32_t kSourceXIR = 256;

struct Values {
    uint64_t r0;
    uint64_t r1;
};

XIRInstruction op(XIROpcode code, uint32_t d, uint32_t a, uint32_t b) {
    return {static_cast<uint32_t>(code), d, a, b, 0};
}

std::vector<XIRInstruction> makeProgram() {
    std::vector<XIRInstruction> source;
    source.reserve(kSourceXIR);
    for (uint32_t i = 0; i < 32; ++i) {
        source.push_back(op(XIROpcode::Add, 2, 0, 1));
        source.push_back(op(XIROpcode::BitXor, 3, 2, 1));
        source.push_back(op(XIROpcode::ShiftLeft, 4, 3, 1));
        source.push_back(op(XIROpcode::BitOr, 5, 4, 2));
        source.push_back(op(XIROpcode::Subtract, 6, 5, 1));
        source.push_back(op(XIROpcode::BitAnd, 7, 6, 0));
        source.push_back(op(XIROpcode::Add, 0, 7, 2));
        source.push_back(op(XIROpcode::BitXor, 1, 1, 0));
    }
    return source;
}

Values reference(Values state) noexcept {
    for (uint32_t i = 0; i < 32; ++i) {
        const uint64_t sum = state.r0 + state.r1;
        uint64_t temp = sum ^ state.r1;
        temp <<= (state.r1 & 63U);
        temp |= sum;
        temp -= state.r1;
        temp &= state.r0;
        state.r0 = temp + sum;
        state.r1 ^= state.r0;
    }
    return state;
}

XECVectorBatchState makeState(uint64_t seed) {
    XECVectorBatchState state{};
    state.contextCount = 8;
    for (uint32_t lane = 0; lane < 8; ++lane) {
        state.registers[0][lane] = 3U + seed * 101U + lane * 17U;
        state.registers[1][lane] = 5U + seed * 37U + lane * 29U;
        state.programCounter[lane] = 0;
        state.steps[lane] = seed + lane;
        state.status[lane] = static_cast<uint32_t>(XECStatus::Running);
    }
    return state;
}

void verifyState(const XECVectorBatchState& before,
                 const XECVectorBatchState& after) {
    assert(after.contextCount == 8);
    for (uint32_t lane = 0; lane < 8; ++lane) {
        const Values expected = reference({
            before.registers[0][lane], before.registers[1][lane]});
        assert(after.registers[0][lane] == expected.r0);
        assert(after.registers[1][lane] == expected.r1);
        assert(after.programCounter[lane] == kSourceXIR);
        assert(after.steps[lane] == before.steps[lane] + kSourceXIR);
        assert(after.status[lane] == static_cast<uint32_t>(XECStatus::BudgetExhausted));
    }
}

}  // namespace

int main() {
    using namespace mosaic::exec;

    XECExecutionPlanCache cache;
    std::shared_ptr<const XECCompiledProgram> program;
    std::string diagnostic;
    bool hit = false;
    assert(cache.getOrCompile(
        makeProgram(), program, hit, diagnostic,
        {.boundaryLiveRegisterMask = 0x3U}));
    assert(program);

    XECCanonicalKernelPlan canonical;
    XECCanonicalAOTPlan aot;
    assert(buildXECCanonicalKernelPlan(*program, canonical, diagnostic));
    assert(buildXECCanonicalAOTPlan(*program, canonical, aot, diagnostic));
    assert(aot.enabledRegions == 1);
    assert(aot.coveredOperations == kSourceXIR);

    XECCanonicalAOTBatchPath path;
    assert(buildXECCanonicalAOTBatchPath(
        *program, canonical, aot, 0, kSourceXIR, path, diagnostic));
    assert(path.valid());

    XECCanonicalAOTCPUExecutor executor;
    constexpr XECCanonicalAOTX8Mode modes[] = {
        XECCanonicalAOTX8Mode::Vector4,
        XECCanonicalAOTX8Mode::HybridVector3Scalar2,
        XECCanonicalAOTX8Mode::HybridVector2Scalar4,
    };

    for (const auto mode : modes) {
        const XECVectorBatchState before = makeState(11U + static_cast<uint32_t>(mode));
        XECVectorBatchState state = before;
        const auto result = executor.executePreparedPackedBatch(
            *program, canonical, aot, path, state, mode);
        assert(result.completed);
        assert(result.usedVectorBackend());
        assert(result.contextCount == 8);
        assert(result.kernelCoveredInstructionsPerContext == kSourceXIR);
        verifyState(before, state);
    }

    for (const auto mode : modes) {
        std::vector<XECVectorBatchState> stream;
        std::vector<XECVectorBatchState> before;
        for (uint64_t seed = 0; seed < 8; ++seed) {
            stream.push_back(makeState(100U + seed));
            before.push_back(stream.back());
        }
        const auto result = executor.executePreparedPackedStream(
            *program, canonical, aot, path, stream, mode);
        assert(result.completed);
        assert(result.usedVectorBackend());
        assert(result.completedBatches == stream.size());
        assert(result.contextCount == 8);
        assert(result.kernelCoveredInstructionsPerContext == kSourceXIR);
        for (size_t index = 0; index < stream.size(); ++index)
            verifyState(before[index], stream[index]);
    }

    // Whole-stream admission is fail-closed: one divergent lane in a later wave
    // prevents every earlier wave from being modified.
    std::vector<XECVectorBatchState> invalid = {
        makeState(501), makeState(502), makeState(503)};
    const auto untouched = invalid;
    invalid[2].programCounter[7] = 1;
    const auto failed = executor.executePreparedPackedStream(
        *program, canonical, aot, path, invalid,
        XECCanonicalAOTX8Mode::HybridVector3Scalar2);
    assert(!failed.completed);
    assert(invalid[0].registers[0][0] == untouched[0].registers[0][0]);
    assert(invalid[0].registers[1][0] == untouched[0].registers[1][0]);
    assert(invalid[0].programCounter[0] == untouched[0].programCounter[0]);
    assert(invalid[0].status[0] == untouched[0].status[0]);

    return 0;
}
