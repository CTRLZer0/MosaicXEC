/*
 * MosaicXEC — canonical dispatchless AOT kernel execution
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECCanonicalAOTExecutor.h>

#include <mosaic/exec/XECReplicatedExecutor.h>
#include <mosaic/exec/XECSIMDExecutor.h>

#include <cstddef>

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define MOSAICXEC_CANONICAL_HAS_NEON128 1
#else
#define MOSAICXEC_CANONICAL_HAS_NEON128 0
#endif

namespace mosaic::exec {
namespace {

[[nodiscard]] bool plansMatch(const XECCompiledProgram& program,
                              const XECCanonicalKernelPlan& canonical,
                              const XECCanonicalAOTPlan& plan) noexcept {
    if (canonical.regions.size() != program.regions.size() ||
        plan.regions.size() != program.regions.size())
        return false;
    if (canonical.executionPlanIdentity != 0 &&
        program.executionPlanIdentity != 0 &&
        canonical.executionPlanIdentity != program.executionPlanIdentity)
        return false;
    if (plan.executionPlanIdentity != 0 &&
        program.executionPlanIdentity != 0 &&
        plan.executionPlanIdentity != program.executionPlanIdentity)
        return false;
    return true;
}

[[nodiscard]] bool topologyEqual(const XECFastOperation& a,
                                 const XECFastOperation& b) noexcept {
    return a.opcode == b.opcode && a.destination == b.destination &&
           a.source0 == b.source0 && a.source1 == b.source1;
}

[[nodiscard]] bool isRecurrence8Motif(
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalKernelRegion& region,
    uint32_t& repetitions) noexcept {
    repetitions = 0;
    if (!region.enabled || region.slotCount != 8 ||
        region.operationCount < 8 || (region.operationCount % 8U) != 0 ||
        region.liveInSlotMask != 0x3U || region.liveOutSlotMask != 0x3U)
        return false;
    if (region.operationOffset > canonical.canonicalOperations.size() ||
        region.operationCount > canonical.canonicalOperations.size() - region.operationOffset)
        return false;

    const auto* op = canonical.canonicalOperations.data() + region.operationOffset;
    const auto matches = [](const XECFastOperation& value,
                            XIROpcode opcode, uint8_t dst,
                            uint8_t s0, uint8_t s1) noexcept {
        return value.opcode == static_cast<uint8_t>(opcode) &&
               value.destination == dst && value.source0 == s0 &&
               value.source1 == s1;
    };

    if (!matches(op[0], XIROpcode::Add,       2, 0, 1) ||
        !matches(op[1], XIROpcode::BitXor,    3, 2, 1) ||
        !matches(op[2], XIROpcode::ShiftLeft, 4, 3, 1) ||
        !matches(op[3], XIROpcode::BitOr,     5, 4, 2) ||
        !matches(op[4], XIROpcode::Subtract,  6, 5, 1) ||
        !matches(op[5], XIROpcode::BitAnd,    7, 6, 0) ||
        !matches(op[6], XIROpcode::Add,       0, 7, 2) ||
        !matches(op[7], XIROpcode::BitXor,    1, 1, 0))
        return false;

    for (uint32_t index = 8; index < region.operationCount; ++index) {
        if (!topologyEqual(op[index], op[index & 7U]))
            return false;
    }
    repetitions = region.operationCount / 8U;
    return repetitions != 0;
}

inline void executeRecurrence8Scalar(uint64_t& s0, uint64_t& s1,
                                     uint32_t repetitions) noexcept {
    for (uint32_t iteration = 0; iteration < repetitions; ++iteration) {
        const uint64_t s2 = s0 + s1;
        const uint64_t s3 = s2 ^ s1;
        const uint64_t s4 = s3 << (s1 & 63U);
        const uint64_t s5 = s4 | s2;
        const uint64_t s6 = s5 - s1;
        const uint64_t s7 = s6 & s0;
        s0 = s7 + s2;
        s1 = s1 ^ s0;
    }
}

#if MOSAICXEC_CANONICAL_HAS_NEON128
inline void executeRecurrence8NEON(uint64x2_t& s0, uint64x2_t& s1,
                                   uint32_t repetitions) noexcept {
    const uint64x2_t shiftMask = vdupq_n_u64(63U);
    for (uint32_t iteration = 0; iteration < repetitions; ++iteration) {
        const uint64x2_t s2 = vaddq_u64(s0, s1);
        const uint64x2_t s3 = veorq_u64(s2, s1);
        const uint64x2_t shift = vandq_u64(s1, shiftMask);
        const uint64x2_t s4 = vshlq_u64(s3, vreinterpretq_s64_u64(shift));
        const uint64x2_t s5 = vorrq_u64(s4, s2);
        const uint64x2_t s6 = vsubq_u64(s5, s1);
        const uint64x2_t s7 = vandq_u64(s6, s0);
        s0 = vaddq_u64(s7, s2);
        s1 = veorq_u64(s1, s0);
    }
}

void executePackedKernel(const XECCanonicalKernelRegion& canonicalRegion,
                         const XECCanonicalAOTRegion& planned,
                         const XECCompiledRegion& region,
                         XECVectorMachineState2& state) noexcept {
    const uint8_t r0 = canonicalRegion.slotToRegister[0];
    const uint8_t r1 = canonicalRegion.slotToRegister[1];
    uint64x2_t s0 = vld1q_u64(state.registers[r0]);
    uint64x2_t s1 = vld1q_u64(state.registers[r1]);
    executeRecurrence8NEON(s0, s1, planned.repetitionCount);
    vst1q_u64(state.registers[r0], s0);
    vst1q_u64(state.registers[r1], s1);
    const uint64_t nextPC = static_cast<uint64_t>(region.startPC) + region.instructionCount;
    state.programCounter[0] = nextPC;
    state.programCounter[1] = nextPC;
    state.steps[0] += region.instructionCount;
    state.steps[1] += region.instructionCount;
}
#endif

}  // namespace

bool buildXECCanonicalAOTPlan(const XECCompiledProgram& program,
                              const XECCanonicalKernelPlan& canonical,
                              XECCanonicalAOTPlan& output,
                              std::string& diagnostic) {
    output = {};
    diagnostic.clear();
    if (canonical.regions.size() != program.regions.size()) {
        diagnostic = "canonical AOT planning requires matching canonical regions";
        return false;
    }
    output.executionPlanIdentity = program.executionPlanIdentity;
    try {
        output.regions.resize(program.regions.size());
        for (size_t index = 0; index < program.regions.size(); ++index) {
            const auto& canonicalRegion = canonical.regions[index];
            auto& region = output.regions[index];
            region.canonicalRegionIndex = static_cast<uint32_t>(index);
            region.structuralHash = canonicalRegion.structuralHash;
            uint32_t repetitions = 0;
            if (isRecurrence8Motif(canonical, canonicalRegion, repetitions)) {
                region.kind = XECCanonicalAOTKernelKind::Recurrence8;
                region.repetitionCount = repetitions;
                region.coveredOperations = canonicalRegion.operationCount;
                region.enabled = true;
                output.coveredOperations += canonicalRegion.operationCount;
                ++output.enabledRegions;
            }
        }
    } catch (...) {
        diagnostic = "failed to allocate canonical AOT kernel plan";
        output = {};
        return false;
    }
    return true;
}

bool XECCanonicalAOTCPUExecutor::executeRegionValues(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& plan,
    uint32_t regionIndex,
    uint64_t& slot0,
    uint64_t& slot1) const noexcept {
    if (!plansMatch(program, canonical, plan) ||
        regionIndex >= program.regions.size() ||
        regionIndex >= canonical.regions.size() ||
        regionIndex >= plan.regions.size())
        return false;
    const auto& planned = plan.regions[regionIndex];
    if (!planned.enabled || planned.kind != XECCanonicalAOTKernelKind::Recurrence8)
        return false;
    executeRecurrence8Scalar(slot0, slot1, planned.repetitionCount);
    return true;
}

bool XECCanonicalAOTCPUExecutor::executeRegion(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& plan,
    uint32_t regionIndex,
    XECMachineState& state) const noexcept {
    if (regionIndex >= program.regions.size() ||
        regionIndex >= canonical.regions.size() ||
        state.status != static_cast<uint32_t>(XECStatus::Running))
        return false;
    const auto& region = program.regions[regionIndex];
    const auto& canonicalRegion = canonical.regions[regionIndex];
    if (region.startPC != state.programCounter || region.instructionCount == 0)
        return false;

    const uint8_t r0 = canonicalRegion.slotToRegister[0];
    const uint8_t r1 = canonicalRegion.slotToRegister[1];
    uint64_t s0 = state.registers[r0];
    uint64_t s1 = state.registers[r1];
    if (!executeRegionValues(program, canonical, plan, regionIndex, s0, s1))
        return false;
    state.registers[r0] = s0;
    state.registers[r1] = s1;
    state.programCounter = static_cast<uint64_t>(region.startPC) + region.instructionCount;
    state.steps += region.instructionCount;
    return true;
}

XECExecutionResult XECCanonicalAOTCPUExecutor::execute(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& plan,
    std::span<std::byte> memory,
    XECMachineState& state,
    uint64_t instructionBudget) const {
    XECReplicatedCPUExecutor fallback;
    if (!plansMatch(program, canonical, plan) || program.empty() ||
        program.regionByPC.size() != program.instructions.size() ||
        state.status != static_cast<uint32_t>(XECStatus::Running))
        return fallback.execute(program, memory, state, instructionBudget);

    uint64_t consumed = 0;
    while (consumed < instructionBudget &&
           state.status == static_cast<uint32_t>(XECStatus::Running)) {
        if (state.programCounter >= program.instructions.size())
            return fallback.execute(program, memory, state, instructionBudget - consumed);
        const size_t pc = static_cast<size_t>(state.programCounter);
        const uint32_t token = program.regionByPC[pc];
        if (token == 0 || token > program.regions.size())
            return fallback.execute(program, memory, state, instructionBudget - consumed);
        const auto& region = program.regions[token - 1];
        const uint64_t remaining = instructionBudget - consumed;
        if (remaining < region.instructionCount ||
            !executeRegion(program, canonical, plan, token - 1, state))
            return fallback.execute(program, memory, state, remaining);
        consumed += region.instructionCount;
    }

    if (state.status == static_cast<uint32_t>(XECStatus::Running))
        state.status = static_cast<uint32_t>(XECStatus::BudgetExhausted);
    return {
        .status = static_cast<XECStatus>(state.status),
        .steps = state.steps,
        .diagnostic = {},
    };
}

XECCanonicalAOTPackedResult XECCanonicalAOTCPUExecutor::executePackedPair(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& plan,
    std::span<std::byte> memory,
    XECVectorMachineState2& state,
    uint64_t instructionBudget) const {
    XECCanonicalAOTPackedResult result;
#if !MOSAICXEC_CANONICAL_HAS_NEON128
    XECSIMDCPUExecutor fallback;
    const auto fallbackResult = fallback.executePackedPair(
        program, memory, state, instructionBudget);
    result.backend = fallbackResult.backend;
    result.status = fallbackResult.status;
    return result;
#else
    if (!plansMatch(program, canonical, plan) || program.empty() ||
        program.regionByPC.size() != program.instructions.size() || !state.lockstep() ||
        state.status[0] != static_cast<uint32_t>(XECStatus::Running)) {
        XECSIMDCPUExecutor fallback;
        const auto fallbackResult = fallback.executePackedPair(
            program, memory, state, instructionBudget);
        result.backend = fallbackResult.backend;
        result.status = fallbackResult.status;
        return result;
    }

    uint64_t consumed = 0;
    while (consumed < instructionBudget && state.lockstep() &&
           state.status[0] == static_cast<uint32_t>(XECStatus::Running)) {
        if (state.programCounter[0] >= program.instructions.size())
            break;
        const size_t pc = static_cast<size_t>(state.programCounter[0]);
        const uint32_t token = program.regionByPC[pc];
        if (token == 0 || token > program.regions.size())
            break;
        const auto& region = program.regions[token - 1];
        const auto& canonicalRegion = canonical.regions[token - 1];
        const auto& planned = plan.regions[token - 1];
        const uint64_t remaining = instructionBudget - consumed;
        if (!planned.enabled || planned.kind != XECCanonicalAOTKernelKind::Recurrence8 ||
            region.startPC != pc || remaining < region.instructionCount)
            break;
        executePackedKernel(canonicalRegion, planned, region, state);
        consumed += region.instructionCount;
        result.kernelCoveredInstructionsPerContext += region.instructionCount;
    }

    if (consumed != instructionBudget) {
        XECSIMDCPUExecutor fallback;
        const auto fallbackResult = fallback.executePackedPair(
            program, memory, state, instructionBudget - consumed);
        result.backend = result.kernelCoveredInstructionsPerContext != 0
            ? XECVectorBackend::NEON128 : fallbackResult.backend;
        result.status = fallbackResult.status;
        return result;
    }

    result.backend = XECVectorBackend::NEON128;
    for (uint32_t lane = 0; lane < kXECVectorStateLanes2; ++lane) {
        if (state.status[lane] == static_cast<uint32_t>(XECStatus::Running))
            state.status[lane] = static_cast<uint32_t>(XECStatus::BudgetExhausted);
        result.status[lane] = static_cast<XECStatus>(state.status[lane]);
    }
    return result;
#endif
}

}  // namespace mosaic::exec
