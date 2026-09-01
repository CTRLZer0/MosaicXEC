/*
 * MosaicXEC — Metal XEC hot-block compilation
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: validated lowering from straight-line XIR into specialized Metal
 * kernels. Linear blocks keep guest registers in private shader registers;
 * register-dataflow blocks use a cooperative threadgroup register file.
 */
#include <mosaic/gpuexec/MetalHotBlock.h>

#include <mosaic/exec/XIRAnalysis.h>
#include <mosaic/exec/XIRDataflow.h>
#include <mosaic/exec/XIRLiveness.h>
#include <mosaic/exec/XIRRegisterUsage.h>

#include "MetalXIRSharedSource.h"

#include <exception>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace mosaic::gpuexec {
namespace {

constexpr size_t kMaximumHotBlockInstructions = 4096;
constexpr size_t kMaximumDataflowWidth = 32;
constexpr uint64_t kMetalDataflowArtifactDomain = 0x5845432d464c4f57ULL;

[[nodiscard]] uint64_t dataflowHash(uint64_t contentHash) noexcept {
    return exec::deriveXIRArtifactHash(contentHash, kMetalDataflowArtifactDomain);
}

[[nodiscard]] std::string validationDiagnostic(const exec::XIRValidationResult& validation) {
    std::ostringstream out;
    out << "invalid XIR at instruction " << validation.instructionIndex << ": ";
    switch (validation.error) {
        case exec::XIRValidationError::None: out << "none"; break;
        case exec::XIRValidationError::EmptyProgram: out << "empty program"; break;
        case exec::XIRValidationError::InvalidOpcode: out << "invalid opcode"; break;
        case exec::XIRValidationError::InvalidRegister: out << "invalid register"; break;
        case exec::XIRValidationError::InvalidBranchTarget: out << "invalid branch target"; break;
    }
    return out.str();
}

[[nodiscard]] std::string privateRegister(uint32_t index) {
    return "r" + std::to_string(index);
}

void emitPrivateRegisterDeclarations(std::ostringstream& source,
                                     const exec::XIRRegisterUsage& usage) {
    const uint32_t materialized = usage.liveInMask | usage.writeMask;
    for (uint32_t index = 0; index < 32; ++index) {
        const uint32_t bit = uint32_t{1} << index;
        if ((materialized & bit) == 0) continue;
        source << "    ulong " << privateRegister(index) << " = ";
        if ((usage.liveInMask & bit) != 0)
            source << "state.registers[" << index << "]";
        else
            source << "0ul";
        source << ";\n";
    }
    source << "    ulong localPC = state.programCounter;\n"
           << "    ulong localSteps = state.steps;\n"
           << "    uint localPredicate = ";
    if (usage.predicateLiveIn)
        source << "state.predicate";
    else
        source << "0u";
    source << ";\n"
           << "    uint localStatus = 0u;\n";
}

void emitPrivateCommit(std::ostringstream& source,
                       uint32_t writtenMask,
                       bool predicateWritten) {
    for (uint32_t index = 0; index < 32; ++index) {
        const uint32_t bit = uint32_t{1} << index;
        if ((writtenMask & bit) == 0) continue;
        source << "    state.registers[" << index << "] = " << privateRegister(index) << ";\n";
    }
    if (predicateWritten) source << "    state.predicate = localPredicate;\n";
    source << "    state.programCounter = localPC;\n"
           << "    state.steps = localSteps;\n"
           << "    state.status = localStatus;\n";
}

void emitPrivateTrap(std::ostringstream& source,
                     uint32_t writtenMask,
                     bool predicateWritten,
                     uint32_t status) {
    source << "        localStatus = " << status << "u;\n";
    emitPrivateCommit(source, writtenMask, predicateWritten);
    source << "        return;\n";
}

void emitPrivateInstructionAccounting(std::ostringstream& source,
                                      size_t instructionCount) {
    if (instructionCount == 0) return;
    source << "    localPC += " << instructionCount << "ul;\n"
           << "    localSteps += " << instructionCount << "ul;\n";
}

void emitPrivateAddressCalculation(std::ostringstream& source,
                                   uint32_t baseRegister,
                                   uint64_t immediate,
                                   std::string_view addressName,
                                   uint32_t writtenMask,
                                   bool predicateWritten) {
    source << "    const ulong " << addressName << "_base = "
           << privateRegister(baseRegister) << ";\n"
           << "    const ulong " << addressName << "_offset = " << immediate << "ul;\n"
           << "    if (" << addressName << "_base > (0xfffffffffffffffful - "
           << addressName << "_offset)) {\n";
    emitPrivateTrap(source, writtenMask, predicateWritten, 5);
    source << "    }\n"
           << "    const ulong " << addressName << " = " << addressName
           << "_base + " << addressName << "_offset;\n"
           << "    if (!xec_valid_u64_range(" << addressName << ", batch.memorySize)) {\n";
    emitPrivateTrap(source, writtenMask, predicateWritten, 5);
    source << "    }\n";
}

void emitPrivateSerialInstruction(std::ostringstream& source,
                                  const exec::XIRInstruction& instruction,
                                  size_t instructionIndex,
                                  uint32_t& writtenMask,
                                  bool& predicateWritten) {
    const auto opcode = static_cast<exec::XIROpcode>(instruction.opcode);
    switch (opcode) {
        case exec::XIROpcode::Nop: break;
        case exec::XIROpcode::MoveImmediate:
            source << "    " << privateRegister(instruction.destination) << " = "
                   << instruction.immediate << "ul;\n";
            writtenMask |= uint32_t{1} << instruction.destination;
            break;
        case exec::XIROpcode::Move:
            source << "    " << privateRegister(instruction.destination) << " = "
                   << privateRegister(instruction.source0) << ";\n";
            writtenMask |= uint32_t{1} << instruction.destination;
            break;
        case exec::XIROpcode::Add:
            source << "    " << privateRegister(instruction.destination) << " = "
                   << privateRegister(instruction.source0) << " + "
                   << privateRegister(instruction.source1) << ";\n";
            writtenMask |= uint32_t{1} << instruction.destination;
            break;
        case exec::XIROpcode::Subtract:
            source << "    " << privateRegister(instruction.destination) << " = "
                   << privateRegister(instruction.source0) << " - "
                   << privateRegister(instruction.source1) << ";\n";
            writtenMask |= uint32_t{1} << instruction.destination;
            break;
        case exec::XIROpcode::BitAnd:
            source << "    " << privateRegister(instruction.destination) << " = "
                   << privateRegister(instruction.source0) << " & "
                   << privateRegister(instruction.source1) << ";\n";
            writtenMask |= uint32_t{1} << instruction.destination;
            break;
        case exec::XIROpcode::BitOr:
            source << "    " << privateRegister(instruction.destination) << " = "
                   << privateRegister(instruction.source0) << " | "
                   << privateRegister(instruction.source1) << ";\n";
            writtenMask |= uint32_t{1} << instruction.destination;
            break;
        case exec::XIROpcode::BitXor:
            source << "    " << privateRegister(instruction.destination) << " = "
                   << privateRegister(instruction.source0) << " ^ "
                   << privateRegister(instruction.source1) << ";\n";
            writtenMask |= uint32_t{1} << instruction.destination;
            break;
        case exec::XIROpcode::ShiftLeft:
            source << "    " << privateRegister(instruction.destination) << " = "
                   << privateRegister(instruction.source0) << " << ("
                   << privateRegister(instruction.source1) << " & 63ul);\n";
            writtenMask |= uint32_t{1} << instruction.destination;
            break;
        case exec::XIROpcode::ShiftRight:
            source << "    " << privateRegister(instruction.destination) << " = "
                   << privateRegister(instruction.source0) << " >> ("
                   << privateRegister(instruction.source1) << " & 63ul);\n";
            writtenMask |= uint32_t{1} << instruction.destination;
            break;
        case exec::XIROpcode::Load64: {
            const std::string addressName = "load_address_" + std::to_string(instructionIndex);
            emitPrivateAddressCalculation(source, instruction.source0, instruction.immediate,
                                          addressName, writtenMask, predicateWritten);
            source << "    " << privateRegister(instruction.destination)
                   << " = xec_load_u64(memory, " << addressName << ");\n";
            writtenMask |= uint32_t{1} << instruction.destination;
            break;
        }
        case exec::XIROpcode::Store64: {
            const std::string addressName = "store_address_" + std::to_string(instructionIndex);
            emitPrivateAddressCalculation(source, instruction.source0, instruction.immediate,
                                          addressName, writtenMask, predicateWritten);
            source << "    xec_store_u64(memory, " << addressName << ", "
                   << privateRegister(instruction.source1) << ");\n";
            break;
        }
        case exec::XIROpcode::CompareEqual:
            source << "    localPredicate = " << privateRegister(instruction.source0)
                   << " == " << privateRegister(instruction.source1) << " ? 1u : 0u;\n";
            predicateWritten = true;
            break;
        case exec::XIROpcode::BranchIf: break;
        case exec::XIROpcode::Halt:
            source << "    localStatus = 1u;\n";
            emitPrivateCommit(source, writtenMask, predicateWritten);
            source << "    return;\n";
            break;
    }
}

void emitThreadgroupInstruction(std::ostringstream& source,
                                const exec::XIRInstruction& instruction) {
    auto reg = [](uint32_t index) { return "localRegisters[" + std::to_string(index) + "]"; };
    switch (static_cast<exec::XIROpcode>(instruction.opcode)) {
        case exec::XIROpcode::Nop: break;
        case exec::XIROpcode::MoveImmediate:
            source << reg(instruction.destination) << " = " << instruction.immediate << "ul;";
            break;
        case exec::XIROpcode::Move:
            source << reg(instruction.destination) << " = " << reg(instruction.source0) << ";";
            break;
        case exec::XIROpcode::Add:
            source << reg(instruction.destination) << " = " << reg(instruction.source0)
                   << " + " << reg(instruction.source1) << ";";
            break;
        case exec::XIROpcode::Subtract:
            source << reg(instruction.destination) << " = " << reg(instruction.source0)
                   << " - " << reg(instruction.source1) << ";";
            break;
        case exec::XIROpcode::BitAnd:
            source << reg(instruction.destination) << " = " << reg(instruction.source0)
                   << " & " << reg(instruction.source1) << ";";
            break;
        case exec::XIROpcode::BitOr:
            source << reg(instruction.destination) << " = " << reg(instruction.source0)
                   << " | " << reg(instruction.source1) << ";";
            break;
        case exec::XIROpcode::BitXor:
            source << reg(instruction.destination) << " = " << reg(instruction.source0)
                   << " ^ " << reg(instruction.source1) << ";";
            break;
        case exec::XIROpcode::ShiftLeft:
            source << reg(instruction.destination) << " = " << reg(instruction.source0)
                   << " << (" << reg(instruction.source1) << " & 63ul);";
            break;
        case exec::XIROpcode::ShiftRight:
            source << reg(instruction.destination) << " = " << reg(instruction.source0)
                   << " >> (" << reg(instruction.source1) << " & 63ul);";
            break;
        case exec::XIROpcode::CompareEqual:
            source << "localPredicate = " << reg(instruction.source0) << " == "
                   << reg(instruction.source1) << " ? 1u : 0u;";
            break;
        case exec::XIROpcode::Load64:
        case exec::XIROpcode::Store64:
        case exec::XIROpcode::BranchIf:
        case exec::XIROpcode::Halt:
            break;
    }
}

[[nodiscard]] std::string makeFunctionName(uint64_t contentHash,
                                           bool dataflowParallel) {
    std::ostringstream functionName;
    functionName << (dataflowParallel ? "mosaic_xec_flow_" : "mosaic_xec_hot_")
                 << std::hex << std::setw(16) << std::setfill('0') << contentHash;
    return functionName.str();
}

[[nodiscard]] bool validateHotBlock(std::span<const exec::XIRInstruction> program,
                                    MetalHotBlockBuildResult& result,
                                    bool allowHalt) {
    const auto validation = exec::validateXIR(program);
    if (!validation.valid()) {
        result.error = MetalHotBlockError::InvalidXIR;
        result.diagnostic = validationDiagnostic(validation);
        return false;
    }
    if (program.size() > kMaximumHotBlockInstructions) {
        result.error = MetalHotBlockError::BlockTooLarge;
        result.diagnostic = "XIR block exceeds Metal hot-block source limit";
        return false;
    }
    const auto profile = exec::analyzeXIR(program);
    if (profile.branchOps != 0) {
        result.error = MetalHotBlockError::ContainsBranch;
        result.diagnostic = "Metal hot-block compiler requires straight-line XIR";
        return false;
    }
    bool sawHalt = false;
    for (size_t index = 0; index < program.size(); ++index) {
        if (static_cast<exec::XIROpcode>(program[index].opcode) != exec::XIROpcode::Halt) continue;
        if (!allowHalt || index + 1 != program.size() || sawHalt) {
            result.error = MetalHotBlockError::InvalidHaltPlacement;
            result.diagnostic = allowHalt
                ? "XIR Halt must be the final instruction of a Metal hot block"
                : "register-dataflow Metal blocks do not support Halt";
            return false;
        }
        sawHalt = true;
    }
    return true;
}

[[nodiscard]] MetalHotBlockSource buildDataflowSource(
    std::span<const exec::XIRInstruction> program,
    const exec::XIRDataflowPlan& plan,
    uint64_t contentHash,
    size_t guestInstructionCount) {
    MetalHotBlockSource block;
    block.contentHash = dataflowHash(contentHash);
    block.functionName = makeFunctionName(block.contentHash, true);
    block.instructionCount = guestInstructionCount;
    block.dataflowParallel = true;
    block.threadgroupWidth = static_cast<uint32_t>(plan.maximumParallelWidth);

    const auto usage = exec::analyzeXIRRegisterUsage(program);
    std::ostringstream source;
    source << detail::kMetalXIRSharedTypes;
    source << "kernel void " << block.functionName << "(\n"
           << "    device XECMachineState* states [[buffer(0)]],\n"
           << "    device uchar* memory [[buffer(1)]],\n"
           << "    device const uint* contextIndices [[buffer(2)]],\n"
           << "    constant XECBatchDescriptor& batch [[buffer(3)]],\n"
           << "    uint groupIndex [[threadgroup_position_in_grid]],\n"
           << "    uint lane [[thread_index_in_threadgroup]]) {\n"
           << "    (void)memory;\n"
           << "    if (groupIndex >= batch.submittedContextCount) return;\n"
           << "    const uint contextIndex = contextIndices[groupIndex];\n"
           << "    if (contextIndex >= batch.stateCapacity) return;\n"
           << "    device XECMachineState& state = states[contextIndex];\n"
           << "    threadgroup ulong localRegisters[32];\n"
           << "    threadgroup uint localPredicate;\n"
           << "    threadgroup uint active;\n"
           << "    if (lane == 0u) {\n"
           << "        active = state.status == 0u ? 1u : 0u;\n"
           << "        localPredicate = 0u;\n"
           << "    }\n";

    uint32_t assignment = 0;
    for (uint32_t index = 0; index < 32; ++index) {
        const uint32_t bit = uint32_t{1} << index;
        if ((usage.liveInMask & bit) == 0) continue;
        source << "    if (lane == " << (assignment % block.threadgroupWidth) << "u) "
               << "localRegisters[" << index << "] = state.registers[" << index << "];\n";
        ++assignment;
    }
    source << "    threadgroup_barrier(mem_threadgroup);\n"
           << "    if (active == 0u) return;\n";

    for (size_t waveIndex = 0; waveIndex < plan.waves.size(); ++waveIndex) {
        const auto& wave = plan.waves[waveIndex];
        for (size_t laneIndex = 0; laneIndex < wave.instructionIndices.size(); ++laneIndex) {
            const uint32_t instructionIndex = wave.instructionIndices[laneIndex];
            source << "    if (lane == " << laneIndex << "u) { ";
            emitThreadgroupInstruction(source, program[instructionIndex]);
            source << " }\n";
        }
        source << "    threadgroup_barrier(mem_threadgroup);\n";
    }

    assignment = 0;
    for (uint32_t index = 0; index < 32; ++index) {
        const uint32_t bit = uint32_t{1} << index;
        if ((usage.writeMask & bit) == 0) continue;
        source << "    if (lane == " << (assignment % block.threadgroupWidth) << "u) "
               << "state.registers[" << index << "] = localRegisters[" << index << "];\n";
        ++assignment;
    }
    source << "    threadgroup_barrier(mem_device);\n"
           << "    if (lane == 0u) {\n";
    if (usage.writesPredicate) source << "        state.predicate = localPredicate;\n";
    source << "        state.programCounter += " << guestInstructionCount << "ul;\n"
           << "        state.steps += " << guestInstructionCount << "ul;\n"
           << "    }\n"
           << "}\n";
    block.source = source.str();
    return block;
}

}  // namespace

MetalHotBlockBuildResult buildMetalHotBlockSource(
    std::span<const exec::XIRInstruction> program) {
    MetalHotBlockBuildResult result;
    if (!validateHotBlock(program, result, true)) return result;

    const auto profile = exec::analyzeXIR(program);
    const auto usage = exec::analyzeXIRRegisterUsage(program);
    const auto liveness = exec::buildXIRLivenessPlan(program, {
        .liveOutRegisterMask = usage.writeMask,
        .predicateLiveOut = usage.writesPredicate,
        .preservePreciseObservationState = true,
    });
    bool sawHalt = false;
    for (const auto& instruction : program) {
        if (static_cast<exec::XIROpcode>(instruction.opcode) == exec::XIROpcode::Halt) {
            sawHalt = true;
            break;
        }
    }

    const uint64_t contentHash = exec::hashXIRContent(program);
    result.block.contentHash = contentHash;
    result.block.functionName = makeFunctionName(contentHash, false);
    result.block.instructionCount = program.size();
    result.block.readsMemory = profile.readsMemory();
    result.block.writesMemory = profile.writesMemory();
    result.block.halts = sawHalt;
    result.block.dataflowParallel = false;
    result.block.threadgroupWidth = 1;

    std::ostringstream source;
    source << detail::kMetalXIRSharedTypes << detail::kMetalXIRMemoryHelpers;
    source << "kernel void " << result.block.functionName << "(\n"
           << "    device XECMachineState* states [[buffer(0)]],\n"
           << "    device uchar* memory [[buffer(1)]],\n"
           << "    device const uint* contextIndices [[buffer(2)]],\n"
           << "    constant XECBatchDescriptor& batch [[buffer(3)]],\n"
           << "    uint gid [[thread_position_in_grid]]) {\n"
           << "    if (gid >= batch.submittedContextCount) return;\n"
           << "    const uint contextIndex = contextIndices[gid];\n"
           << "    if (contextIndex >= batch.stateCapacity) return;\n"
           << "    device XECMachineState& state = states[contextIndex];\n"
           << "    if (state.status != 0u) return;\n";
    emitPrivateRegisterDeclarations(source, usage);

    uint32_t writtenMask = 0;
    bool predicateWritten = false;
    size_t deferredAccounting = 0;
    for (size_t index = 0; index < program.size(); ++index) {
        const bool deadPureWrite = liveness.succeeded() &&
            exec::xirInstructionIsDeadPureWrite(program[index], liveness.plan.liveAfter[index]);
        if (deadPureWrite) {
            ++deferredAccounting;
            continue;
        }
        emitPrivateInstructionAccounting(source, deferredAccounting + 1);
        deferredAccounting = 0;
        emitPrivateSerialInstruction(source, program[index], index, writtenMask, predicateWritten);
    }
    emitPrivateInstructionAccounting(source, deferredAccounting);

    if (!sawHalt) emitPrivateCommit(source, writtenMask, predicateWritten);
    source << "}\n";
    result.block.source = source.str();
    return result;
}

MetalHotBlockBuildResult buildMetalRegisterDataflowSource(
    std::span<const exec::XIRInstruction> program) {
    MetalHotBlockBuildResult result;
    if (!validateHotBlock(program, result, false)) return result;

    std::span<const exec::XIRInstruction> loweringProgram = program;
    std::vector<exec::XIRInstruction> compactedProgram;
    const auto usage = exec::analyzeXIRRegisterUsage(program);
    const auto liveness = exec::buildXIRLivenessPlan(program, {
        .liveOutRegisterMask = usage.writeMask,
        .predicateLiveOut = usage.writesPredicate,
        .preservePreciseObservationState = true,
    });
    if (liveness.succeeded() && liveness.plan.deadPureInstructionCount != 0) {
        try {
            compactedProgram.reserve(program.size() - liveness.plan.deadPureInstructionCount);
            for (size_t index = 0; index < program.size(); ++index) {
                if (exec::xirInstructionIsDeadPureWrite(
                        program[index], liveness.plan.liveAfter[index])) continue;
                compactedProgram.push_back(program[index]);
            }
            if (!compactedProgram.empty()) loweringProgram = compactedProgram;
        } catch (const std::exception&) {
            compactedProgram.clear();
            loweringProgram = program;
        }
    }

    const auto dataflow = exec::buildRegisterDataflowPlan(loweringProgram);
    if (!dataflow.succeeded()) {
        result.error = MetalHotBlockError::DataflowUnavailable;
        result.diagnostic = dataflow.diagnostic.empty()
            ? "XIR block cannot be represented as a register-dataflow Metal block"
            : dataflow.diagnostic;
        return result;
    }
    if (!dataflow.plan.parallel()) {
        result.error = MetalHotBlockError::DataflowUnavailable;
        result.diagnostic = "XIR block has no useful register-level parallelism";
        return result;
    }
    if (dataflow.plan.maximumParallelWidth > kMaximumDataflowWidth) {
        result.error = MetalHotBlockError::DataflowUnavailable;
        result.diagnostic = "XIR dataflow width exceeds the conservative Metal lane limit";
        return result;
    }

    result.block = buildDataflowSource(
        loweringProgram, dataflow.plan, exec::hashXIRContent(program), program.size());
    return result;
}

}  // namespace mosaic::gpuexec
