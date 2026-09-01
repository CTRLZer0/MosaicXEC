/*
 * MosaicXEC — persistent packed SIMD execution
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: executes two lane-packed contexts directly from XECVectorMachineState2
 * so schedulers can keep state in SoA form across hot regions. No runtime host
 * code generation or executable-memory mutation is performed.
 */
#include <mosaic/exec/XECSIMDExecutor.h>

#include <mosaic/exec/XECReplicatedExecutor.h>

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define MOSAICXEC_PACKED_HAS_NEON128 1
#else
#define MOSAICXEC_PACKED_HAS_NEON128 0
#endif

namespace mosaic::exec {
namespace {

XECPackedExecutionResult executeScalarPairFallback(
    const XECCompiledProgram& program,
    std::span<std::byte> memory,
    XECVectorMachineState2& packed,
    uint64_t instructionBudget) {
    XECMachineState first{};
    XECMachineState second{};
    unpackXECVectorState2(packed, first, second);
    XECReplicatedCPUExecutor replicated;
    const auto firstResult = replicated.execute(
        program, memory, first, instructionBudget);
    const auto secondResult = replicated.execute(
        program, memory, second, instructionBudget);
    packXECVectorState2(first, second, packed);
    return {
        .backend = XECVectorBackend::Scalar,
        .vectorizedInstructionsPerContext = 0,
        .status = {firstResult.status, secondResult.status},
    };
}

#if MOSAICXEC_PACKED_HAS_NEON128

#define XEC_PACKED_VECTOR_DISPATCH(OPERATION, REGISTERS)                               \
    do {                                                                                \
        const XECFastOperation& xecOperation = (OPERATION);                            \
        switch (static_cast<XIROpcode>(xecOperation.opcode)) {                         \
            case XIROpcode::Nop:                                                       \
                break;                                                                  \
            case XIROpcode::MoveImmediate:                                             \
                (REGISTERS)[xecOperation.destination] =                                \
                    vdupq_n_u64(xecOperation.immediate);                               \
                break;                                                                  \
            case XIROpcode::Move:                                                      \
                (REGISTERS)[xecOperation.destination] =                                \
                    (REGISTERS)[xecOperation.source0];                                 \
                break;                                                                  \
            case XIROpcode::Add:                                                       \
                (REGISTERS)[xecOperation.destination] = vaddq_u64(                     \
                    (REGISTERS)[xecOperation.source0],                                 \
                    (REGISTERS)[xecOperation.source1]);                                \
                break;                                                                  \
            case XIROpcode::Subtract:                                                  \
                (REGISTERS)[xecOperation.destination] = vsubq_u64(                     \
                    (REGISTERS)[xecOperation.source0],                                 \
                    (REGISTERS)[xecOperation.source1]);                                \
                break;                                                                  \
            case XIROpcode::BitAnd:                                                    \
                (REGISTERS)[xecOperation.destination] = vandq_u64(                     \
                    (REGISTERS)[xecOperation.source0],                                 \
                    (REGISTERS)[xecOperation.source1]);                                \
                break;                                                                  \
            case XIROpcode::BitOr:                                                     \
                (REGISTERS)[xecOperation.destination] = vorrq_u64(                     \
                    (REGISTERS)[xecOperation.source0],                                 \
                    (REGISTERS)[xecOperation.source1]);                                \
                break;                                                                  \
            case XIROpcode::BitXor:                                                    \
                (REGISTERS)[xecOperation.destination] = veorq_u64(                     \
                    (REGISTERS)[xecOperation.source0],                                 \
                    (REGISTERS)[xecOperation.source1]);                                \
                break;                                                                  \
            case XIROpcode::ShiftLeft: {                                               \
                const uint64x2_t counts = vandq_u64(                                   \
                    (REGISTERS)[xecOperation.source1], vdupq_n_u64(63U));              \
                (REGISTERS)[xecOperation.destination] = vshlq_u64(                    \
                    (REGISTERS)[xecOperation.source0],                                 \
                    vreinterpretq_s64_u64(counts));                                    \
                break;                                                                  \
            }                                                                           \
            case XIROpcode::ShiftRight: {                                              \
                const uint64x2_t counts = vandq_u64(                                   \
                    (REGISTERS)[xecOperation.source1], vdupq_n_u64(63U));              \
                (REGISTERS)[xecOperation.destination] = vshlq_u64(                    \
                    (REGISTERS)[xecOperation.source0],                                 \
                    vnegq_s64(vreinterpretq_s64_u64(counts)));                         \
                break;                                                                  \
            }                                                                           \
            case XIROpcode::Load64:                                                    \
            case XIROpcode::Store64:                                                   \
            case XIROpcode::CompareEqual:                                              \
            case XIROpcode::BranchIf:                                                  \
            case XIROpcode::Halt:                                                      \
                break;                                                                  \
        }                                                                               \
    } while (false)

void executePackedRegion(const XECCompiledProgram& program,
                         const XECCompiledRegion& region,
                         XECVectorMachineState2& state) noexcept {
    uint64x2_t registers[32];
    const uint32_t liveIn = region.liveInRegisterMask == 0
        ? 0xffffffffU : region.liveInRegisterMask;
    for (uint32_t index = 0; index < 32; ++index) {
        const uint32_t bit = uint32_t{1} << index;
        if ((liveIn & bit) != 0)
            registers[index] = vld1q_u64(state.registers[index]);
    }

    const XECFastOperation* operation =
        program.fastOperations.data() + region.operationOffset;
    uint32_t remaining = region.operationCount;
    while (remaining >= kXECReplicatedDispatchWidth) {
        XEC_PACKED_VECTOR_DISPATCH(operation[0], registers);
        XEC_PACKED_VECTOR_DISPATCH(operation[1], registers);
        XEC_PACKED_VECTOR_DISPATCH(operation[2], registers);
        XEC_PACKED_VECTOR_DISPATCH(operation[3], registers);
        XEC_PACKED_VECTOR_DISPATCH(operation[4], registers);
        XEC_PACKED_VECTOR_DISPATCH(operation[5], registers);
        XEC_PACKED_VECTOR_DISPATCH(operation[6], registers);
        XEC_PACKED_VECTOR_DISPATCH(operation[7], registers);
        operation += kXECReplicatedDispatchWidth;
        remaining -= kXECReplicatedDispatchWidth;
    }
    while (remaining != 0) {
        XEC_PACKED_VECTOR_DISPATCH(*operation++, registers);
        --remaining;
    }

    const uint32_t liveOut = region.liveOutRegisterMask;
    for (uint32_t index = 0; index < 32; ++index) {
        const uint32_t bit = uint32_t{1} << index;
        if ((liveOut & bit) != 0)
            vst1q_u64(state.registers[index], registers[index]);
    }

    const uint64_t nextPC =
        static_cast<uint64_t>(region.startPC) + region.instructionCount;
    state.programCounter[0] = nextPC;
    state.programCounter[1] = nextPC;
    state.steps[0] += region.instructionCount;
    state.steps[1] += region.instructionCount;
}

#undef XEC_PACKED_VECTOR_DISPATCH

#endif  // MOSAICXEC_PACKED_HAS_NEON128

}  // namespace

XECPackedExecutionResult XECSIMDCPUExecutor::executePackedPair(
    const XECCompiledProgram& program,
    std::span<std::byte> memory,
    XECVectorMachineState2& state,
    uint64_t instructionBudget) const {
#if !MOSAICXEC_PACKED_HAS_NEON128
    return executeScalarPairFallback(program, memory, state, instructionBudget);
#else
    if (program.empty() ||
        program.regionByPC.size() != program.instructions.size() ||
        !state.lockstep() ||
        state.status[0] != static_cast<uint32_t>(XECStatus::Running)) {
        return executeScalarPairFallback(program, memory, state, instructionBudget);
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
        const uint64_t remainingBudget = instructionBudget - consumed;
        if (region.constant || region.operationCount == 0 ||
            region.startPC != pc || remainingBudget < region.instructionCount)
            break;

        executePackedRegion(program, region, state);
        consumed += region.instructionCount;
    }

    XECPackedExecutionResult result;
    result.vectorizedInstructionsPerContext = consumed;
    if (consumed != 0)
        result.backend = XECVectorBackend::NEON128;

    if (consumed != instructionBudget) {
        const uint64_t remainingBudget = instructionBudget - consumed;
        const auto fallback = executeScalarPairFallback(
            program, memory, state, remainingBudget);
        result.status = fallback.status;
        return result;
    }

    for (uint32_t lane = 0; lane < kXECVectorStateLanes2; ++lane) {
        if (state.status[lane] == static_cast<uint32_t>(XECStatus::Running))
            state.status[lane] = static_cast<uint32_t>(XECStatus::BudgetExhausted);
        result.status[lane] = static_cast<XECStatus>(state.status[lane]);
    }
    return result;
#endif
}

}  // namespace mosaic::exec
