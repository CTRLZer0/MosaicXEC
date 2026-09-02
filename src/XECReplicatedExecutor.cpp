/*
 * MosaicXEC — replicated-dispatch CPU execution tier
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECReplicatedExecutor.h>

#include <mosaic/exec/XECRegionResultCache.h>

namespace mosaic::exec {
namespace {

#define XEC_REPLICATED_DISPATCH(OPERATION, REGISTERS)                                  \
    do {                                                                                \
        const XECFastOperation& xecOperation = (OPERATION);                            \
        switch (static_cast<XIROpcode>(xecOperation.opcode)) {                         \
            case XIROpcode::Nop:                                                       \
                break;                                                                  \
            case XIROpcode::MoveImmediate:                                             \
                (REGISTERS)[xecOperation.destination] = xecOperation.immediate;         \
                break;                                                                  \
            case XIROpcode::Move:                                                      \
                (REGISTERS)[xecOperation.destination] =                                \
                    (REGISTERS)[xecOperation.source0];                                 \
                break;                                                                  \
            case XIROpcode::Add:                                                       \
                (REGISTERS)[xecOperation.destination] =                                \
                    (REGISTERS)[xecOperation.source0] +                                \
                    (REGISTERS)[xecOperation.source1];                                 \
                break;                                                                  \
            case XIROpcode::Subtract:                                                  \
                (REGISTERS)[xecOperation.destination] =                                \
                    (REGISTERS)[xecOperation.source0] -                                \
                    (REGISTERS)[xecOperation.source1];                                 \
                break;                                                                  \
            case XIROpcode::BitAnd:                                                    \
                (REGISTERS)[xecOperation.destination] =                                \
                    (REGISTERS)[xecOperation.source0] &                                \
                    (REGISTERS)[xecOperation.source1];                                 \
                break;                                                                  \
            case XIROpcode::BitOr:                                                     \
                (REGISTERS)[xecOperation.destination] =                                \
                    (REGISTERS)[xecOperation.source0] |                                \
                    (REGISTERS)[xecOperation.source1];                                 \
                break;                                                                  \
            case XIROpcode::BitXor:                                                    \
                (REGISTERS)[xecOperation.destination] =                                \
                    (REGISTERS)[xecOperation.source0] ^                                \
                    (REGISTERS)[xecOperation.source1];                                 \
                break;                                                                  \
            case XIROpcode::ShiftLeft:                                                 \
                (REGISTERS)[xecOperation.destination] =                                \
                    (REGISTERS)[xecOperation.source0] <<                               \
                    ((REGISTERS)[xecOperation.source1] & 63U);                         \
                break;                                                                  \
            case XIROpcode::ShiftRight:                                                \
                (REGISTERS)[xecOperation.destination] =                                \
                    (REGISTERS)[xecOperation.source0] >>                               \
                    ((REGISTERS)[xecOperation.source1] & 63U);                         \
                break;                                                                  \
            case XIROpcode::Load64:                                                    \
            case XIROpcode::Store64:                                                   \
            case XIROpcode::CompareEqual:                                              \
            case XIROpcode::BranchIf:                                                  \
            case XIROpcode::Halt:                                                      \
            case XIROpcode::Load8:                                                     \
            case XIROpcode::Load16:                                                    \
            case XIROpcode::Load32:                                                    \
            case XIROpcode::Load8Signed:                                               \
            case XIROpcode::Load16Signed:                                              \
            case XIROpcode::Store8:                                                    \
            case XIROpcode::Store16:                                                   \
            case XIROpcode::Store32:                                                   \
            case XIROpcode::Multiply:                                                  \
            case XIROpcode::ShiftRightArithmetic:                                      \
            case XIROpcode::RotateRight32:                                             \
            case XIROpcode::SetEqual:                                                  \
            case XIROpcode::SetNotEqual:                                               \
            case XIROpcode::SetLessUnsigned:                                           \
            case XIROpcode::SetLessSigned:                                             \
                break;                                                                  \
        }                                                                               \
    } while (false)

void executeReplicatedRegion(const XECCompiledProgram& program,
                             const XECCompiledRegion& region,
                             XECMachineState& state) noexcept {
    const XECFastOperation* operation =
        program.fastOperations.data() + region.operationOffset;
    uint32_t remaining = region.operationCount;
    uint64_t* const registers = state.registers;

    while (remaining >= kXECReplicatedDispatchWidth) {
        XEC_REPLICATED_DISPATCH(operation[0], registers);
        XEC_REPLICATED_DISPATCH(operation[1], registers);
        XEC_REPLICATED_DISPATCH(operation[2], registers);
        XEC_REPLICATED_DISPATCH(operation[3], registers);
        XEC_REPLICATED_DISPATCH(operation[4], registers);
        XEC_REPLICATED_DISPATCH(operation[5], registers);
        XEC_REPLICATED_DISPATCH(operation[6], registers);
        XEC_REPLICATED_DISPATCH(operation[7], registers);
        operation += kXECReplicatedDispatchWidth;
        remaining -= kXECReplicatedDispatchWidth;
    }

    while (remaining != 0) {
        XEC_REPLICATED_DISPATCH(*operation++, registers);
        --remaining;
    }

    state.programCounter = static_cast<uint64_t>(region.startPC) +
                           region.instructionCount;
    state.steps += region.instructionCount;
}

#undef XEC_REPLICATED_DISPATCH

}  // namespace

XECExecutionResult XECReplicatedCPUExecutor::execute(
    const XECCompiledProgram& program,
    std::span<std::byte> memory,
    XECMachineState& state,
    uint64_t instructionBudget,
    XECRegionResultCache* resultCache) const {
    XECCPUExecutor baseline;
    if (program.empty() || program.regionByPC.size() != program.instructions.size())
        return baseline.execute(program, memory, state, instructionBudget);
    if (state.status != static_cast<uint32_t>(XECStatus::Running))
        return baseline.execute(program, memory, state, instructionBudget);

    uint64_t consumed = 0;
    while (consumed < instructionBudget &&
           state.status == static_cast<uint32_t>(XECStatus::Running)) {
        if (state.programCounter >= program.instructions.size())
            return baseline.execute(program, memory, state, instructionBudget - consumed);

        const size_t pc = static_cast<size_t>(state.programCounter);
        const uint32_t token = program.regionByPC[pc];
        const uint64_t remainingBudget = instructionBudget - consumed;

        if (token != 0 && token <= program.regions.size()) {
            const auto& region = program.regions[token - 1];
            if (!region.constant && region.operationCount != 0 &&
                region.startPC == pc &&
                remainingBudget >= region.instructionCount) {
                XECMachineState before{};
                const bool cacheEligible = resultCache != nullptr &&
                    program.executionPlanIdentity != 0 &&
                    resultCache->eligible(region);
                if (cacheEligible) {
                    if (resultCache->tryApply(
                            program.executionPlanIdentity, token, region, state)) {
                        state.programCounter = static_cast<uint64_t>(region.startPC) +
                                               region.instructionCount;
                        state.steps += region.instructionCount;
                        consumed += region.instructionCount;
                        continue;
                    }
                    before = state;
                }

                executeReplicatedRegion(program, region, state);
                if (cacheEligible) {
                    resultCache->record(
                        program.executionPlanIdentity, token, region, before, state);
                }
                consumed += region.instructionCount;
                continue;
            }
        }

        // Memory, control flow, new guest primitives, constant regions and
        // partial budgets retain the stable baseline semantics.
        return baseline.execute(program, memory, state, remainingBudget);
    }

    if (state.status == static_cast<uint32_t>(XECStatus::Running))
        state.status = static_cast<uint32_t>(XECStatus::BudgetExhausted);
    return {
        .status = static_cast<XECStatus>(state.status),
        .steps = state.steps,
        .diagnostic = {},
    };
}

}  // namespace mosaic::exec
