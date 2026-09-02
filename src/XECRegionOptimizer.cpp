/*
 * MosaicXEC — CPU region optimizer
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECRegionOptimizer.h>

#include <array>
#include <limits>
#include <utility>
#include <vector>

#include <mosaic/exec/XIRLiveness.h>

namespace mosaic::exec {
namespace {

constexpr size_t kRegisterCount = 32;

[[nodiscard]] uint64_t foldBinary(XIROpcode opcode,
                                  uint64_t lhs,
                                  uint64_t rhs) noexcept {
    switch (opcode) {
        case XIROpcode::Add: return lhs + rhs;
        case XIROpcode::Subtract: return lhs - rhs;
        case XIROpcode::BitAnd: return lhs & rhs;
        case XIROpcode::BitOr: return lhs | rhs;
        case XIROpcode::BitXor: return lhs ^ rhs;
        case XIROpcode::ShiftLeft: return lhs << (rhs & 63U);
        case XIROpcode::ShiftRight: return lhs >> (rhs & 63U);
        default: return 0;
    }
}

[[nodiscard]] XECFastOperation compact(const XIRInstruction& instruction) noexcept {
    return {
        .immediate = instruction.immediate,
        .opcode = static_cast<uint8_t>(instruction.opcode),
        .destination = static_cast<uint8_t>(instruction.destination),
        .source0 = static_cast<uint8_t>(instruction.source0),
        .source1 = static_cast<uint8_t>(instruction.source1),
    };
}

[[nodiscard]] XIRInstruction constantMove(uint32_t destination,
                                          uint64_t value) noexcept {
    return {
        .opcode = static_cast<uint32_t>(XIROpcode::MoveImmediate),
        .destination = destination,
        .source0 = 0,
        .source1 = 0,
        .immediate = value,
    };
}

[[nodiscard]] XIRInstruction registerMove(uint32_t destination,
                                          uint32_t source) noexcept {
    return {
        .opcode = static_cast<uint32_t>(XIROpcode::Move),
        .destination = destination,
        .source0 = source,
        .source1 = 0,
        .immediate = 0,
    };
}

void updateKnowledge(const XIRInstruction& instruction,
                     std::array<bool, kRegisterCount>& known,
                     std::array<uint64_t, kRegisterCount>& values,
                     std::array<uint32_t, kRegisterCount>& aliases) noexcept {
    const auto opcode = static_cast<XIROpcode>(instruction.opcode);
    switch (opcode) {
        case XIROpcode::MoveImmediate:
            known[instruction.destination] = true;
            values[instruction.destination] = instruction.immediate;
            aliases[instruction.destination] = instruction.destination;
            break;
        case XIROpcode::Move:
            known[instruction.destination] = known[instruction.source0];
            if (known[instruction.destination])
                values[instruction.destination] = values[instruction.source0];
            aliases[instruction.destination] = aliases[instruction.source0];
            break;
        case XIROpcode::Add:
        case XIROpcode::Subtract:
        case XIROpcode::BitAnd:
        case XIROpcode::BitOr:
        case XIROpcode::BitXor:
        case XIROpcode::ShiftLeft:
        case XIROpcode::ShiftRight:
            known[instruction.destination] =
                known[instruction.source0] && known[instruction.source1];
            if (known[instruction.destination]) {
                values[instruction.destination] = foldBinary(
                    opcode,
                    values[instruction.source0],
                    values[instruction.source1]);
            }
            aliases[instruction.destination] = instruction.destination;
            break;
        case XIROpcode::Nop:
        case XIROpcode::Load64:
        case XIROpcode::Store64:
        case XIROpcode::CompareEqual:
        case XIROpcode::BranchIf:
        case XIROpcode::Halt:
        case XIROpcode::Load8:
        case XIROpcode::Load16:
        case XIROpcode::Load32:
        case XIROpcode::Load8Signed:
        case XIROpcode::Load16Signed:
        case XIROpcode::Store8:
        case XIROpcode::Store16:
        case XIROpcode::Store32:
        case XIROpcode::Multiply:
        case XIROpcode::ShiftRightArithmetic:
        case XIROpcode::RotateRight32:
        case XIROpcode::SetEqual:
        case XIROpcode::SetNotEqual:
        case XIROpcode::SetLessUnsigned:
        case XIROpcode::SetLessSigned:
            break;
    }
}

[[nodiscard]] bool specializeBinary(
    const XIRInstruction& instruction,
    const std::array<bool, kRegisterCount>& known,
    const std::array<uint64_t, kRegisterCount>& values,
    const std::array<uint32_t, kRegisterCount>& aliases,
    XIRInstruction& specialized) noexcept {
    const auto opcode = static_cast<XIROpcode>(instruction.opcode);
    const bool lhsKnown = known[instruction.source0];
    const bool rhsKnown = known[instruction.source1];

    if (lhsKnown && rhsKnown) {
        specialized = constantMove(
            instruction.destination,
            foldBinary(opcode,
                       values[instruction.source0],
                       values[instruction.source1]));
        return true;
    }

    if (instruction.source0 == instruction.source1) {
        switch (opcode) {
            case XIROpcode::Subtract:
            case XIROpcode::BitXor:
                specialized = constantMove(instruction.destination, 0);
                return true;
            case XIROpcode::BitAnd:
            case XIROpcode::BitOr:
                specialized = registerMove(
                    instruction.destination, aliases[instruction.source0]);
                return true;
            default:
                break;
        }
    }

    if (lhsKnown) {
        const uint64_t lhs = values[instruction.source0];
        switch (opcode) {
            case XIROpcode::Add:
            case XIROpcode::BitOr:
            case XIROpcode::BitXor:
                if (lhs == 0) {
                    specialized = registerMove(
                        instruction.destination, aliases[instruction.source1]);
                    return true;
                }
                break;
            case XIROpcode::BitAnd:
                if (lhs == 0) {
                    specialized = constantMove(instruction.destination, 0);
                    return true;
                }
                if (lhs == std::numeric_limits<uint64_t>::max()) {
                    specialized = registerMove(
                        instruction.destination, aliases[instruction.source1]);
                    return true;
                }
                break;
            default:
                break;
        }
    }

    if (rhsKnown) {
        const uint64_t rhs = values[instruction.source1];
        switch (opcode) {
            case XIROpcode::Add:
            case XIROpcode::Subtract:
            case XIROpcode::BitOr:
            case XIROpcode::BitXor:
                if (rhs == 0) {
                    specialized = registerMove(
                        instruction.destination, aliases[instruction.source0]);
                    return true;
                }
                break;
            case XIROpcode::BitAnd:
                if (rhs == 0) {
                    specialized = constantMove(instruction.destination, 0);
                    return true;
                }
                if (rhs == std::numeric_limits<uint64_t>::max()) {
                    specialized = registerMove(
                        instruction.destination, aliases[instruction.source0]);
                    return true;
                }
                break;
            case XIROpcode::ShiftLeft:
            case XIROpcode::ShiftRight:
                if ((rhs & 63U) == 0) {
                    specialized = registerMove(
                        instruction.destination, aliases[instruction.source0]);
                    return true;
                }
                break;
            default:
                break;
        }
    }

    if (opcode == XIROpcode::BitOr) {
        if ((lhsKnown && values[instruction.source0] ==
                         std::numeric_limits<uint64_t>::max()) ||
            (rhsKnown && values[instruction.source1] ==
                         std::numeric_limits<uint64_t>::max())) {
            specialized = constantMove(
                instruction.destination,
                std::numeric_limits<uint64_t>::max());
            return true;
        }
    }

    return false;
}

[[nodiscard]] bool specializeConstants(
    std::span<const XIRInstruction> source,
    std::vector<XIRInstruction>& specialized,
    uint64_t& foldedCount) {
    specialized.assign(source.begin(), source.end());

    std::array<bool, kRegisterCount> known{};
    std::array<uint64_t, kRegisterCount> values{};
    std::array<uint32_t, kRegisterCount> aliases{};
    for (uint32_t index = 0; index < kRegisterCount; ++index)
        aliases[index] = index;

    for (size_t index = 0; index < source.size(); ++index) {
        const auto& instruction = source[index];
        const auto opcode = static_cast<XIROpcode>(instruction.opcode);

        switch (opcode) {
            case XIROpcode::Nop:
            case XIROpcode::MoveImmediate:
                break;

            case XIROpcode::Move:
                if (known[instruction.source0]) {
                    specialized[index] = constantMove(
                        instruction.destination,
                        values[instruction.source0]);
                    ++foldedCount;
                }
                break;

            case XIROpcode::Add:
            case XIROpcode::Subtract:
            case XIROpcode::BitAnd:
            case XIROpcode::BitOr:
            case XIROpcode::BitXor:
            case XIROpcode::ShiftLeft:
            case XIROpcode::ShiftRight: {
                XIRInstruction reduced;
                if (specializeBinary(instruction, known, values, aliases, reduced)) {
                    specialized[index] = reduced;
                    ++foldedCount;
                }
                break;
            }

            case XIROpcode::Load64:
            case XIROpcode::Store64:
            case XIROpcode::CompareEqual:
            case XIROpcode::BranchIf:
            case XIROpcode::Halt:
            case XIROpcode::Load8:
            case XIROpcode::Load16:
            case XIROpcode::Load32:
            case XIROpcode::Load8Signed:
            case XIROpcode::Load16Signed:
            case XIROpcode::Store8:
            case XIROpcode::Store16:
            case XIROpcode::Store32:
            case XIROpcode::Multiply:
            case XIROpcode::ShiftRightArithmetic:
            case XIROpcode::RotateRight32:
            case XIROpcode::SetEqual:
            case XIROpcode::SetNotEqual:
            case XIROpcode::SetLessUnsigned:
            case XIROpcode::SetLessSigned:
                return false;
        }

        updateKnowledge(specialized[index], known, values, aliases);
    }
    return true;
}

}  // namespace

bool optimizeXECCompiledRegions(XECCompiledProgram& program,
                                XECRegionOptimizationStats& stats,
                                std::string& diagnostic,
                                XECRegionOptimizationOptions options) {
    stats = {};
    diagnostic.clear();

    if (program.empty() || program.regionByPC.size() != program.instructions.size()) {
        diagnostic = "region optimizer requires a structurally compiled XEC program";
        return false;
    }

    try {
        std::vector<XECFastOperation> optimized;
        optimized.reserve(program.fastOperations.size());
        std::vector<XIRInstruction> specialized;

        uint64_t totalElided = 0;
        uint64_t totalFolded = 0;

        for (auto& region : program.regions) {
            if (region.instructionCount == 0 ||
                region.startPC > program.instructions.size() ||
                region.instructionCount >
                    program.instructions.size() - region.startPC) {
                diagnostic = "compiled region metadata is out of bounds";
                return false;
            }

            if (region.constant) {
                if (region.patchCount <= region.instructionCount)
                    totalElided += region.instructionCount - region.patchCount;
                continue;
            }

            const auto source = std::span<const XIRInstruction>(program.instructions)
                .subspan(region.startPC, region.instructionCount);

            uint64_t regionFolded = 0;
            if (!specializeConstants(source, specialized, regionFolded)) {
                diagnostic = "non-pure instruction leaked into a fused pure region";
                return false;
            }

            const auto liveness = buildXIRLivenessPlan(
                specialized,
                {
                    .liveOutRegisterMask = options.boundaryLiveRegisterMask,
                    .predicateLiveOut = false,
                    .preservePreciseObservationState = false,
                });
            if (!liveness.succeeded() ||
                liveness.plan.liveAfter.size() != specialized.size()) {
                diagnostic = liveness.diagnostic.empty()
                    ? "failed to build XIR liveness for fused region"
                    : liveness.diagnostic;
                return false;
            }

            if (optimized.size() > std::numeric_limits<uint32_t>::max()) {
                diagnostic = "optimized region operation offset exceeds 32-bit format";
                return false;
            }
            region.operationOffset = static_cast<uint32_t>(optimized.size());

            ++stats.optimizedRegions;
            stats.originalOperations += source.size();
            stats.constantInstructionsFolded += regionFolded;
            totalFolded += regionFolded;

            for (size_t index = 0; index < specialized.size(); ++index) {
                const auto& instruction = specialized[index];
                if (xirInstructionIsDeadPureWrite(
                        instruction, liveness.plan.liveAfter[index])) {
                    ++stats.deadInstructionsElided;
                    ++totalElided;
                    continue;
                }
                optimized.push_back(compact(instruction));
            }

            const size_t operationCount = optimized.size() - region.operationOffset;
            if (operationCount > std::numeric_limits<uint32_t>::max()) {
                diagnostic = "optimized region operation count exceeds 32-bit format";
                return false;
            }
            region.operationCount = static_cast<uint32_t>(operationCount);
            stats.optimizedOperations += operationCount;
        }

        program.fastOperations = std::move(optimized);
        program.elidedInstructionCount = totalElided;
        program.foldedInstructionCount = totalFolded;
        return true;
    } catch (...) {
        diagnostic = "allocation failure while optimizing fused XEC regions";
        return false;
    }
}

}  // namespace mosaic::exec
