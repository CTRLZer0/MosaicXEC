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

constexpr uint32_t kAllRegistersLive = 0xffffffffU;
constexpr size_t kRegisterCount = 32;

[[nodiscard]] bool isBinaryALU(XIROpcode opcode) noexcept {
    switch (opcode) {
        case XIROpcode::Add:
        case XIROpcode::Subtract:
        case XIROpcode::BitAnd:
        case XIROpcode::BitOr:
        case XIROpcode::BitXor:
        case XIROpcode::ShiftLeft:
        case XIROpcode::ShiftRight:
            return true;
        default:
            return false;
    }
}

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

[[nodiscard]] XECFastOperation constantMove(uint8_t destination,
                                            uint64_t value) noexcept {
    return {
        .immediate = value,
        .opcode = static_cast<uint8_t>(XIROpcode::MoveImmediate),
        .destination = destination,
    };
}

}  // namespace

bool optimizeXECCompiledRegions(XECCompiledProgram& program,
                                XECRegionOptimizationStats& stats,
                                std::string& diagnostic) {
    stats = {};
    diagnostic.clear();

    if (program.empty() || program.regionByPC.size() != program.instructions.size()) {
        diagnostic = "region optimizer requires a structurally compiled XEC program";
        return false;
    }

    try {
        std::vector<XECFastOperation> optimized;
        optimized.reserve(program.fastOperations.size());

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
                // Constant regions already represent the strongest safe form:
                // only final architectural register patches execute at runtime.
                totalElided += region.instructionCount;
                if (region.patchCount < region.instructionCount)
                    totalElided -= region.patchCount;
                continue;
            }

            const auto source = std::span<const XIRInstruction>(program.instructions)
                .subspan(region.startPC, region.instructionCount);
            const auto liveness = buildXIRLivenessPlan(
                source,
                {
                    .liveOutRegisterMask = kAllRegistersLive,
                    .predicateLiveOut = false,
                    .preservePreciseObservationState = false,
                });
            if (!liveness.succeeded() || liveness.plan.liveAfter.size() != source.size()) {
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

            std::array<bool, kRegisterCount> known{};
            std::array<uint64_t, kRegisterCount> values{};

            ++stats.optimizedRegions;
            stats.originalOperations += source.size();

            for (size_t index = 0; index < source.size(); ++index) {
                const auto& instruction = source[index];
                const auto opcode = static_cast<XIROpcode>(instruction.opcode);

                if (xirInstructionIsDeadPureWrite(
                        instruction, liveness.plan.liveAfter[index])) {
                    ++stats.deadInstructionsElided;
                    ++totalElided;
                    if (opcode != XIROpcode::Nop) {
                        // There cannot be a read of this value before a later
                        // overwrite, otherwise liveness would keep the write.
                        known[instruction.destination] = false;
                    }
                    continue;
                }

                switch (opcode) {
                    case XIROpcode::Nop:
                        ++stats.deadInstructionsElided;
                        ++totalElided;
                        break;

                    case XIROpcode::MoveImmediate:
                        known[instruction.destination] = true;
                        values[instruction.destination] = instruction.immediate;
                        optimized.push_back(compact(instruction));
                        break;

                    case XIROpcode::Move:
                        if (known[instruction.source0]) {
                            known[instruction.destination] = true;
                            values[instruction.destination] = values[instruction.source0];
                            optimized.push_back(constantMove(
                                static_cast<uint8_t>(instruction.destination),
                                values[instruction.destination]));
                            ++stats.constantInstructionsFolded;
                            ++totalFolded;
                        } else {
                            known[instruction.destination] = false;
                            optimized.push_back(compact(instruction));
                        }
                        break;

                    case XIROpcode::Add:
                    case XIROpcode::Subtract:
                    case XIROpcode::BitAnd:
                    case XIROpcode::BitOr:
                    case XIROpcode::BitXor:
                    case XIROpcode::ShiftLeft:
                    case XIROpcode::ShiftRight:
                        if (known[instruction.source0] && known[instruction.source1]) {
                            known[instruction.destination] = true;
                            values[instruction.destination] = foldBinary(
                                opcode,
                                values[instruction.source0],
                                values[instruction.source1]);
                            optimized.push_back(constantMove(
                                static_cast<uint8_t>(instruction.destination),
                                values[instruction.destination]));
                            ++stats.constantInstructionsFolded;
                            ++totalFolded;
                        } else {
                            known[instruction.destination] = false;
                            optimized.push_back(compact(instruction));
                        }
                        break;

                    case XIROpcode::Load64:
                    case XIROpcode::Store64:
                    case XIROpcode::CompareEqual:
                    case XIROpcode::BranchIf:
                    case XIROpcode::Halt:
                        diagnostic = "non-pure instruction leaked into a fused pure region";
                        return false;
                }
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
