/*
 * MosaicXEC — dispatchless and SIMD CPU execution tiers
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * No runtime host code generation is performed here. Opcode-specialized loops
 * and vector primitives are ordinary build-time compiled code.
 */
#include <mosaic/exec/XECDispatchlessExecutor.h>
#include <mosaic/exec/XECSIMDExecutor.h>

#include <mosaic/exec/XECReplicatedExecutor.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define MOSAICXEC_HAS_NEON128 1
#else
#define MOSAICXEC_HAS_NEON128 0
#endif

namespace mosaic::exec {
namespace {

[[nodiscard]] bool planMatches(const XECCompiledProgram& program,
                               const XECWaveKernelPlan& plan) noexcept {
    if (program.regionByPC.size() != program.instructions.size())
        return false;
    if (plan.regions.size() != program.regions.size())
        return false;
    if (plan.executionPlanIdentity != 0 && program.executionPlanIdentity != 0 &&
        plan.executionPlanIdentity != program.executionPlanIdentity)
        return false;
    return true;
}

template <XIROpcode Opcode>
inline void executeScalarOperation(const XECFastOperation& operation,
                                   uint64_t* registers) noexcept {
    if constexpr (Opcode == XIROpcode::Nop) {
        (void)operation;
        (void)registers;
    } else if constexpr (Opcode == XIROpcode::MoveImmediate) {
        registers[operation.destination] = operation.immediate;
    } else if constexpr (Opcode == XIROpcode::Move) {
        registers[operation.destination] = registers[operation.source0];
    } else if constexpr (Opcode == XIROpcode::Add) {
        registers[operation.destination] =
            registers[operation.source0] + registers[operation.source1];
    } else if constexpr (Opcode == XIROpcode::Subtract) {
        registers[operation.destination] =
            registers[operation.source0] - registers[operation.source1];
    } else if constexpr (Opcode == XIROpcode::BitAnd) {
        registers[operation.destination] =
            registers[operation.source0] & registers[operation.source1];
    } else if constexpr (Opcode == XIROpcode::BitOr) {
        registers[operation.destination] =
            registers[operation.source0] | registers[operation.source1];
    } else if constexpr (Opcode == XIROpcode::BitXor) {
        registers[operation.destination] =
            registers[operation.source0] ^ registers[operation.source1];
    } else if constexpr (Opcode == XIROpcode::ShiftLeft) {
        registers[operation.destination] =
            registers[operation.source0] << (registers[operation.source1] & 63U);
    } else if constexpr (Opcode == XIROpcode::ShiftRight) {
        registers[operation.destination] =
            registers[operation.source0] >> (registers[operation.source1] & 63U);
    }
}

template <XIROpcode Opcode>
inline void executeScalarGroup(const XECCompiledProgram& program,
                               const XECWaveKernelPlan& plan,
                               const XECWaveKernelGroup& group,
                               uint64_t* registers) noexcept {
    const uint32_t* indexes = plan.operationIndices.data() + group.operationIndexOffset;
    for (uint32_t i = 0; i < group.operationCount; ++i)
        executeScalarOperation<Opcode>(program.fastOperations[indexes[i]], registers);
}

inline void executeDispatchlessGroup(const XECCompiledProgram& program,
                                     const XECWaveKernelPlan& plan,
                                     const XECWaveKernelGroup& group,
                                     uint64_t* registers) noexcept {
    switch (static_cast<XIROpcode>(group.opcode)) {
        case XIROpcode::Nop:
            executeScalarGroup<XIROpcode::Nop>(program, plan, group, registers);
            return;
        case XIROpcode::MoveImmediate:
            executeScalarGroup<XIROpcode::MoveImmediate>(program, plan, group, registers);
            return;
        case XIROpcode::Move:
            executeScalarGroup<XIROpcode::Move>(program, plan, group, registers);
            return;
        case XIROpcode::Add:
            executeScalarGroup<XIROpcode::Add>(program, plan, group, registers);
            return;
        case XIROpcode::Subtract:
            executeScalarGroup<XIROpcode::Subtract>(program, plan, group, registers);
            return;
        case XIROpcode::BitAnd:
            executeScalarGroup<XIROpcode::BitAnd>(program, plan, group, registers);
            return;
        case XIROpcode::BitOr:
            executeScalarGroup<XIROpcode::BitOr>(program, plan, group, registers);
            return;
        case XIROpcode::BitXor:
            executeScalarGroup<XIROpcode::BitXor>(program, plan, group, registers);
            return;
        case XIROpcode::ShiftLeft:
            executeScalarGroup<XIROpcode::ShiftLeft>(program, plan, group, registers);
            return;
        case XIROpcode::ShiftRight:
            executeScalarGroup<XIROpcode::ShiftRight>(program, plan, group, registers);
            return;
        case XIROpcode::Load64:
        case XIROpcode::Store64:
        case XIROpcode::CompareEqual:
        case XIROpcode::BranchIf:
        case XIROpcode::Halt:
            return;
    }
}

void executeDispatchlessRegion(const XECCompiledProgram& program,
                               const XECWaveKernelPlan& plan,
                               const XECCompiledRegion& region,
                               const XECWaveKernelRegion& planned,
                               XECMachineState& state) noexcept {
    uint64_t* const registers = state.registers;
    for (uint32_t groupIndex = 0; groupIndex < planned.groupCount; ++groupIndex) {
        const auto& group = plan.groups[planned.groupOffset + groupIndex];
        executeDispatchlessGroup(program, plan, group, registers);
    }
    state.programCounter = static_cast<uint64_t>(region.startPC) + region.instructionCount;
    state.steps += region.instructionCount;
}

#if MOSAICXEC_HAS_NEON128

[[nodiscard]] inline uint64x2_t makeU64Pair(uint64_t first, uint64_t second) noexcept {
    uint64x2_t value = vdupq_n_u64(first);
    return vsetq_lane_u64(second, value, 1);
}

[[nodiscard]] inline int64x2_t makeShiftPair(uint64_t first, uint64_t second,
                                             bool right) noexcept {
    const int64_t firstCount = static_cast<int64_t>(first & 63U);
    const int64_t secondCount = static_cast<int64_t>(second & 63U);
    int64x2_t value = vdupq_n_s64(right ? -firstCount : firstCount);
    return vsetq_lane_s64(right ? -secondCount : secondCount, value, 1);
}

template <XIROpcode Opcode>
inline void executeSIMDPair(const XECFastOperation& first,
                            const XECFastOperation& second,
                            uint64_t* registers) noexcept {
    if constexpr (Opcode == XIROpcode::MoveImmediate) {
        const uint64x2_t result = makeU64Pair(first.immediate, second.immediate);
        registers[first.destination] = vgetq_lane_u64(result, 0);
        registers[second.destination] = vgetq_lane_u64(result, 1);
    } else if constexpr (Opcode == XIROpcode::Move) {
        const uint64x2_t result = makeU64Pair(
            registers[first.source0], registers[second.source0]);
        registers[first.destination] = vgetq_lane_u64(result, 0);
        registers[second.destination] = vgetq_lane_u64(result, 1);
    } else if constexpr (Opcode == XIROpcode::ShiftLeft) {
        const uint64x2_t lhs = makeU64Pair(
            registers[first.source0], registers[second.source0]);
        const uint64x2_t result = vshlq_u64(lhs, makeShiftPair(
            registers[first.source1], registers[second.source1], false));
        registers[first.destination] = vgetq_lane_u64(result, 0);
        registers[second.destination] = vgetq_lane_u64(result, 1);
    } else if constexpr (Opcode == XIROpcode::ShiftRight) {
        const uint64x2_t lhs = makeU64Pair(
            registers[first.source0], registers[second.source0]);
        const uint64x2_t result = vshlq_u64(lhs, makeShiftPair(
            registers[first.source1], registers[second.source1], true));
        registers[first.destination] = vgetq_lane_u64(result, 0);
        registers[second.destination] = vgetq_lane_u64(result, 1);
    } else {
        const uint64x2_t lhs = makeU64Pair(
            registers[first.source0], registers[second.source0]);
        const uint64x2_t rhs = makeU64Pair(
            registers[first.source1], registers[second.source1]);
        uint64x2_t result{};
        if constexpr (Opcode == XIROpcode::Add)
            result = vaddq_u64(lhs, rhs);
        else if constexpr (Opcode == XIROpcode::Subtract)
            result = vsubq_u64(lhs, rhs);
        else if constexpr (Opcode == XIROpcode::BitAnd)
            result = vandq_u64(lhs, rhs);
        else if constexpr (Opcode == XIROpcode::BitOr)
            result = vorrq_u64(lhs, rhs);
        else if constexpr (Opcode == XIROpcode::BitXor)
            result = veorq_u64(lhs, rhs);
        registers[first.destination] = vgetq_lane_u64(result, 0);
        registers[second.destination] = vgetq_lane_u64(result, 1);
    }
}

template <XIROpcode Opcode>
inline void executeSIMDGroup(const XECCompiledProgram& program,
                             const XECWaveKernelPlan& plan,
                             const XECWaveKernelGroup& group,
                             uint64_t* registers) noexcept {
    const uint32_t* indexes = plan.operationIndices.data() + group.operationIndexOffset;
    uint32_t index = 0;
    for (; index + 1 < group.operationCount; index += 2) {
        executeSIMDPair<Opcode>(program.fastOperations[indexes[index]],
                                program.fastOperations[indexes[index + 1]],
                                registers);
    }
    if (index < group.operationCount)
        executeScalarOperation<Opcode>(program.fastOperations[indexes[index]], registers);
}

inline void executeSIMDGroupDispatch(const XECCompiledProgram& program,
                                     const XECWaveKernelPlan& plan,
                                     const XECWaveKernelGroup& group,
                                     uint64_t* registers) noexcept {
    switch (static_cast<XIROpcode>(group.opcode)) {
        case XIROpcode::MoveImmediate:
            executeSIMDGroup<XIROpcode::MoveImmediate>(program, plan, group, registers);
            return;
        case XIROpcode::Move:
            executeSIMDGroup<XIROpcode::Move>(program, plan, group, registers);
            return;
        case XIROpcode::Add:
            executeSIMDGroup<XIROpcode::Add>(program, plan, group, registers);
            return;
        case XIROpcode::Subtract:
            executeSIMDGroup<XIROpcode::Subtract>(program, plan, group, registers);
            return;
        case XIROpcode::BitAnd:
            executeSIMDGroup<XIROpcode::BitAnd>(program, plan, group, registers);
            return;
        case XIROpcode::BitOr:
            executeSIMDGroup<XIROpcode::BitOr>(program, plan, group, registers);
            return;
        case XIROpcode::BitXor:
            executeSIMDGroup<XIROpcode::BitXor>(program, plan, group, registers);
            return;
        case XIROpcode::ShiftLeft:
            executeSIMDGroup<XIROpcode::ShiftLeft>(program, plan, group, registers);
            return;
        case XIROpcode::ShiftRight:
            executeSIMDGroup<XIROpcode::ShiftRight>(program, plan, group, registers);
            return;
        case XIROpcode::Nop:
        case XIROpcode::Load64:
        case XIROpcode::Store64:
        case XIROpcode::CompareEqual:
        case XIROpcode::BranchIf:
        case XIROpcode::Halt:
            executeDispatchlessGroup(program, plan, group, registers);
            return;
    }
}

void executeSIMDRegion(const XECCompiledProgram& program,
                       const XECWaveKernelPlan& plan,
                       const XECCompiledRegion& region,
                       const XECWaveKernelRegion& planned,
                       XECMachineState& state) noexcept {
    uint64_t* const registers = state.registers;
    for (uint32_t groupIndex = 0; groupIndex < planned.groupCount; ++groupIndex) {
        const auto& group = plan.groups[planned.groupOffset + groupIndex];
        if (group.simd64x2Eligible && group.operationCount >= 2)
            executeSIMDGroupDispatch(program, plan, group, registers);
        else
            executeDispatchlessGroup(program, plan, group, registers);
    }
    state.programCounter = static_cast<uint64_t>(region.startPC) + region.instructionCount;
    state.steps += region.instructionCount;
}

inline void executeVectorOperation(const XECFastOperation& operation,
                                   uint64x2_t* registers) noexcept {
    switch (static_cast<XIROpcode>(operation.opcode)) {
        case XIROpcode::Nop:
            return;
        case XIROpcode::MoveImmediate:
            registers[operation.destination] = vdupq_n_u64(operation.immediate);
            return;
        case XIROpcode::Move:
            registers[operation.destination] = registers[operation.source0];
            return;
        case XIROpcode::Add:
            registers[operation.destination] = vaddq_u64(
                registers[operation.source0], registers[operation.source1]);
            return;
        case XIROpcode::Subtract:
            registers[operation.destination] = vsubq_u64(
                registers[operation.source0], registers[operation.source1]);
            return;
        case XIROpcode::BitAnd:
            registers[operation.destination] = vandq_u64(
                registers[operation.source0], registers[operation.source1]);
            return;
        case XIROpcode::BitOr:
            registers[operation.destination] = vorrq_u64(
                registers[operation.source0], registers[operation.source1]);
            return;
        case XIROpcode::BitXor:
            registers[operation.destination] = veorq_u64(
                registers[operation.source0], registers[operation.source1]);
            return;
        case XIROpcode::ShiftLeft: {
            const uint64x2_t masked = vandq_u64(
                registers[operation.source1], vdupq_n_u64(63U));
            registers[operation.destination] = vshlq_u64(
                registers[operation.source0], vreinterpretq_s64_u64(masked));
            return;
        }
        case XIROpcode::ShiftRight: {
            const uint64x2_t masked = vandq_u64(
                registers[operation.source1], vdupq_n_u64(63U));
            const int64x2_t counts = vnegq_s64(vreinterpretq_s64_u64(masked));
            registers[operation.destination] = vshlq_u64(
                registers[operation.source0], counts);
            return;
        }
        case XIROpcode::Load64:
        case XIROpcode::Store64:
        case XIROpcode::CompareEqual:
        case XIROpcode::BranchIf:
        case XIROpcode::Halt:
            return;
    }
}

void executeVectorRegionPair(const XECCompiledProgram& program,
                             const XECCompiledRegion& region,
                             XECMachineState& first,
                             XECMachineState& second) noexcept {
    uint64x2_t vectorRegisters[32];
    const uint32_t liveIn = region.liveInRegisterMask == 0
        ? 0xffffffffU : region.liveInRegisterMask;
    for (uint32_t index = 0; index < 32; ++index) {
        const uint32_t bit = uint32_t{1} << index;
        if ((liveIn & bit) != 0)
            vectorRegisters[index] = makeU64Pair(
                first.registers[index], second.registers[index]);
    }

    const XECFastOperation* operation =
        program.fastOperations.data() + region.operationOffset;
    uint32_t remaining = region.operationCount;
    while (remaining >= kXECReplicatedDispatchWidth) {
        executeVectorOperation(operation[0], vectorRegisters);
        executeVectorOperation(operation[1], vectorRegisters);
        executeVectorOperation(operation[2], vectorRegisters);
        executeVectorOperation(operation[3], vectorRegisters);
        executeVectorOperation(operation[4], vectorRegisters);
        executeVectorOperation(operation[5], vectorRegisters);
        executeVectorOperation(operation[6], vectorRegisters);
        executeVectorOperation(operation[7], vectorRegisters);
        operation += kXECReplicatedDispatchWidth;
        remaining -= kXECReplicatedDispatchWidth;
    }
    while (remaining != 0) {
        executeVectorOperation(*operation++, vectorRegisters);
        --remaining;
    }

    const uint32_t liveOut = region.liveOutRegisterMask;
    for (uint32_t index = 0; index < 32; ++index) {
        const uint32_t bit = uint32_t{1} << index;
        if ((liveOut & bit) == 0)
            continue;
        first.registers[index] = vgetq_lane_u64(vectorRegisters[index], 0);
        second.registers[index] = vgetq_lane_u64(vectorRegisters[index], 1);
    }
    const uint64_t nextPC = static_cast<uint64_t>(region.startPC) + region.instructionCount;
    first.programCounter = nextPC;
    second.programCounter = nextPC;
    first.steps += region.instructionCount;
    second.steps += region.instructionCount;
}

#endif  // MOSAICXEC_HAS_NEON128

[[nodiscard]] XECExecutionResult finishResult(XECMachineState& state) {
    if (state.status == static_cast<uint32_t>(XECStatus::Running))
        state.status = static_cast<uint32_t>(XECStatus::BudgetExhausted);
    return {
        .status = static_cast<XECStatus>(state.status),
        .steps = state.steps,
        .diagnostic = {},
    };
}

}  // namespace

XECExecutionResult XECDispatchlessCPUExecutor::execute(
    const XECCompiledProgram& program,
    const XECWaveKernelPlan& plan,
    std::span<std::byte> memory,
    XECMachineState& state,
    uint64_t instructionBudget) const {
    XECReplicatedCPUExecutor fallback;
    if (!planMatches(program, plan) || program.empty() ||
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
        const auto& planned = plan.regions[token - 1];
        const uint64_t remainingBudget = instructionBudget - consumed;
        if (region.constant || region.startPC != pc ||
            remainingBudget < region.instructionCount || !planned.enabled ||
            planned.groupCount >= region.operationCount) {
            return fallback.execute(program, memory, state, remainingBudget);
        }

        executeDispatchlessRegion(program, plan, region, planned, state);
        consumed += region.instructionCount;
    }
    return finishResult(state);
}

XECExecutionResult XECSIMDCPUExecutor::execute(
    const XECCompiledProgram& program,
    const XECWaveKernelPlan& plan,
    std::span<std::byte> memory,
    XECMachineState& state,
    uint64_t instructionBudget) const {
    XECReplicatedCPUExecutor fallback;
#if !MOSAICXEC_HAS_NEON128
    (void)plan;
    return fallback.execute(program, memory, state, instructionBudget);
#else
    if (!planMatches(program, plan) || program.empty() ||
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
        const auto& planned = plan.regions[token - 1];
        const uint64_t remainingBudget = instructionBudget - consumed;
        if (region.constant || region.startPC != pc ||
            remainingBudget < region.instructionCount || !planned.enabled ||
            planned.simdPairOperationCount < 2) {
            return fallback.execute(program, memory, state, remainingBudget);
        }
        executeSIMDRegion(program, plan, region, planned, state);
        consumed += region.instructionCount;
    }
    return finishResult(state);
#endif
}

XECPairedExecutionResult XECSIMDCPUExecutor::executePair(
    const XECCompiledProgram& program,
    std::span<std::byte> memory,
    XECMachineState& first,
    XECMachineState& second,
    uint64_t instructionBudget) const {
    XECPairedExecutionResult result;
    XECReplicatedCPUExecutor fallback;
#if !MOSAICXEC_HAS_NEON128
    result.first = fallback.execute(program, memory, first, instructionBudget);
    result.second = fallback.execute(program, memory, second, instructionBudget);
    return result;
#else
    if (program.empty() || program.regionByPC.size() != program.instructions.size() ||
        first.status != static_cast<uint32_t>(XECStatus::Running) ||
        second.status != static_cast<uint32_t>(XECStatus::Running) ||
        first.programCounter != second.programCounter) {
        result.first = fallback.execute(program, memory, first, instructionBudget);
        result.second = fallback.execute(program, memory, second, instructionBudget);
        return result;
    }

    uint64_t consumed = 0;
    while (consumed < instructionBudget &&
           first.status == static_cast<uint32_t>(XECStatus::Running) &&
           second.status == static_cast<uint32_t>(XECStatus::Running)) {
        if (first.programCounter != second.programCounter ||
            first.programCounter >= program.instructions.size())
            break;
        const size_t pc = static_cast<size_t>(first.programCounter);
        const uint32_t token = program.regionByPC[pc];
        if (token == 0 || token > program.regions.size())
            break;
        const auto& region = program.regions[token - 1];
        const uint64_t remainingBudget = instructionBudget - consumed;
        if (region.constant || region.operationCount == 0 || region.startPC != pc ||
            remainingBudget < region.instructionCount)
            break;

        executeVectorRegionPair(program, region, first, second);
        consumed += region.instructionCount;
        result.vectorizedInstructionsPerContext += region.instructionCount;
    }

    if (consumed != instructionBudget) {
        const uint64_t remainingBudget = instructionBudget - consumed;
        result.first = fallback.execute(program, memory, first, remainingBudget);
        result.second = fallback.execute(program, memory, second, remainingBudget);
    } else {
        result.first = finishResult(first);
        result.second = finishResult(second);
    }
    if (result.vectorizedInstructionsPerContext != 0)
        result.backend = XECVectorBackend::NEON128;
    return result;
#endif
}

}  // namespace mosaic::exec
