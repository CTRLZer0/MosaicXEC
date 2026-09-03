#include <mosaic/exec/XIRAnalysis.h>

#include <algorithm>
#include <vector>

namespace mosaic::exec {
namespace {
constexpr uint64_t kFNVOffsetBasis = 1469598103934665603ULL;
constexpr uint64_t kFNVPrime = 1099511628211ULL;
[[nodiscard]] constexpr bool validRegister(uint32_t index) noexcept { return index < 32; }
[[nodiscard]] constexpr uint32_t registerBit(uint32_t index) noexcept { return validRegister(index) ? (uint32_t{1} << index) : 0; }
void hashWord(uint64_t& hash, uint64_t value) noexcept {
    for (unsigned shift = 0; shift < 64; shift += 8) { hash ^= static_cast<uint8_t>((value >> shift) & 0xffU); hash *= kFNVPrime; }
}
[[nodiscard]] XIRValidationResult invalid(XIRValidationError error, size_t instructionIndex) noexcept { return {.error = error, .instructionIndex = instructionIndex}; }

[[nodiscard]] bool isLoad(XIROpcode opcode) noexcept {
    switch (opcode) {
        case XIROpcode::Load8:
        case XIROpcode::Load16:
        case XIROpcode::Load32:
        case XIROpcode::Load8Signed:
        case XIROpcode::Load16Signed:
        case XIROpcode::Load64:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] bool isStore(XIROpcode opcode) noexcept {
    switch (opcode) {
        case XIROpcode::Store8:
        case XIROpcode::Store16:
        case XIROpcode::Store32:
        case XIROpcode::Store64:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] bool isSimpleScalarFP(XIROpcode opcode) noexcept {
    switch (opcode) {
        case XIROpcode::FPAdd32:
        case XIROpcode::FPSub32:
        case XIROpcode::FPMul32:
        case XIROpcode::FPDiv32:
        case XIROpcode::FPAdd64:
        case XIROpcode::FPSub64:
        case XIROpcode::FPMul64:
        case XIROpcode::FPDiv64:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] bool isCheckedScalarFP32(XIROpcode opcode) noexcept {
    switch (opcode) {
        case XIROpcode::FPAdd32Checked:
        case XIROpcode::FPSub32Checked:
        case XIROpcode::FPMul32Checked:
        case XIROpcode::FPDiv32Checked:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] constexpr uint32_t checkedFPStatusRegister(
    const XIRInstruction& instruction) noexcept {
    return static_cast<uint32_t>(instruction.immediate & 31U);
}
}  // namespace

XIRInstructionAccess xirInstructionAccess(const XIRInstruction& instruction) noexcept {
    XIRInstructionAccess access;
    const auto read = [&](uint32_t index) { if (!validRegister(index)) { access.validRegisters = false; return; } access.readRegisterMask |= registerBit(index); };
    const auto write = [&](uint32_t index) { if (!validRegister(index)) { access.validRegisters = false; return; } access.writeRegisterMask |= registerBit(index); };
    const auto opcode = static_cast<XIROpcode>(instruction.opcode);
    switch (opcode) {
        case XIROpcode::Nop: access.dataflowEligible = true; break;
        case XIROpcode::MoveImmediate: write(instruction.destination); access.dataflowEligible = true; break;
        case XIROpcode::Move: read(instruction.source0); write(instruction.destination); access.dataflowEligible = true; break;
        case XIROpcode::Add: case XIROpcode::Subtract: case XIROpcode::BitAnd: case XIROpcode::BitOr: case XIROpcode::BitXor: case XIROpcode::ShiftLeft: case XIROpcode::ShiftRight:
            read(instruction.source0); read(instruction.source1); write(instruction.destination); access.dataflowEligible = true; break;
        case XIROpcode::Multiply: case XIROpcode::ShiftRightArithmetic: case XIROpcode::RotateRight32:
        case XIROpcode::SetEqual: case XIROpcode::SetNotEqual: case XIROpcode::SetLessUnsigned: case XIROpcode::SetLessSigned:
            read(instruction.source0); read(instruction.source1); write(instruction.destination); break;
        case XIROpcode::FPAdd32: case XIROpcode::FPSub32: case XIROpcode::FPMul32: case XIROpcode::FPDiv32:
        case XIROpcode::FPAdd64: case XIROpcode::FPSub64: case XIROpcode::FPMul64: case XIROpcode::FPDiv64:
            read(instruction.source0); read(instruction.source1); write(instruction.destination); access.dataflowEligible = true; break;
        case XIROpcode::FPAdd32Checked:
        case XIROpcode::FPSub32Checked:
        case XIROpcode::FPMul32Checked:
        case XIROpcode::FPDiv32Checked: {
            const auto status = checkedFPStatusRegister(instruction);
            read(instruction.source0);
            read(instruction.source1);
            read(status);
            write(instruction.destination);
            write(status);
            access.dataflowEligible = true;
            break;
        }
        case XIROpcode::Load8: case XIROpcode::Load16: case XIROpcode::Load32: case XIROpcode::Load8Signed: case XIROpcode::Load16Signed: case XIROpcode::Load64:
            read(instruction.source0); write(instruction.destination); break;
        case XIROpcode::Store8: case XIROpcode::Store16: case XIROpcode::Store32: case XIROpcode::Store64:
            read(instruction.source0); read(instruction.source1); break;
        case XIROpcode::CompareEqual: read(instruction.source0); read(instruction.source1); access.writesPredicate = true; access.dataflowEligible = true; break;
        case XIROpcode::BranchIf: access.readsPredicate = true; break;
        case XIROpcode::Halt: break;
        default: access.validOpcode = false; access.validRegisters = false; access.dataflowEligible = false; break;
    }
    return access;
}

uint64_t hashXIRContent(std::span<const XIRInstruction> program) noexcept {
    uint64_t hash = kFNVOffsetBasis; hashWord(hash, program.size());
    for (const auto& instruction : program) { hashWord(hash, instruction.opcode); hashWord(hash, instruction.destination); hashWord(hash, instruction.source0); hashWord(hash, instruction.source1); hashWord(hash, instruction.immediate); }
    return hash == 0 ? 1 : hash;
}

uint64_t deriveXIRArtifactHash(uint64_t contentHash, uint64_t domainTag) noexcept {
    uint64_t hash = kFNVOffsetBasis;
    hashWord(hash, domainTag);
    hashWord(hash, contentHash);
    return hash == 0 ? 1 : hash;
}

XIRValidationResult validateXIR(std::span<const XIRInstruction> program) noexcept {
    if (program.empty()) return invalid(XIRValidationError::EmptyProgram, 0);
    for (size_t index = 0; index < program.size(); ++index) {
        const auto& instruction = program[index]; const auto access = xirInstructionAccess(instruction);
        if (!access.validOpcode) return invalid(XIRValidationError::InvalidOpcode, index);
        if (!access.validRegisters) return invalid(XIRValidationError::InvalidRegister, index);
        const auto opcode = static_cast<XIROpcode>(instruction.opcode);
        if (opcode == XIROpcode::BranchIf && instruction.immediate >= program.size()) return invalid(XIRValidationError::InvalidBranchTarget, index);
        if (isSimpleScalarFP(opcode) && instruction.immediate != 0U) return invalid(XIRValidationError::InvalidImmediate, index);
        if (isCheckedScalarFP32(opcode) && (instruction.immediate & ~uint64_t{31}) != 0U)
            return invalid(XIRValidationError::InvalidImmediate, index);
    }
    return {};
}

XIREffect effectsForInstruction(const XIRInstruction& instruction) noexcept {
    const auto access = xirInstructionAccess(instruction); if (!access.validOpcode) return XIREffect::MayTrap;
    XIREffect effects = XIREffect::None;
    if (access.readRegisterMask != 0) effects = effects | XIREffect::ReadsRegisters;
    if (access.writeRegisterMask != 0) effects = effects | XIREffect::WritesRegisters;
    if (access.readsPredicate || access.writesPredicate) effects = effects | XIREffect::Predicate;
    const auto opcode = static_cast<XIROpcode>(instruction.opcode);
    if (isLoad(opcode))
        return effects | XIREffect::ReadsMemory | XIREffect::MayTrap;
    if (isStore(opcode))
        return effects | XIREffect::WritesMemory | XIREffect::MayTrap;
    switch (opcode) {
        case XIROpcode::Nop: break;
        case XIROpcode::MoveImmediate: case XIROpcode::Move:
        case XIROpcode::Add: case XIROpcode::Subtract: case XIROpcode::BitAnd: case XIROpcode::BitOr: case XIROpcode::BitXor: case XIROpcode::ShiftLeft: case XIROpcode::ShiftRight:
        case XIROpcode::Multiply: case XIROpcode::ShiftRightArithmetic: case XIROpcode::RotateRight32:
        case XIROpcode::SetEqual: case XIROpcode::SetNotEqual: case XIROpcode::SetLessUnsigned: case XIROpcode::SetLessSigned:
        case XIROpcode::FPAdd32: case XIROpcode::FPSub32: case XIROpcode::FPMul32: case XIROpcode::FPDiv32:
        case XIROpcode::FPAdd64: case XIROpcode::FPSub64: case XIROpcode::FPMul64: case XIROpcode::FPDiv64:
        case XIROpcode::FPAdd32Checked: case XIROpcode::FPSub32Checked: case XIROpcode::FPMul32Checked: case XIROpcode::FPDiv32Checked:
        case XIROpcode::CompareEqual:
            effects = effects | XIREffect::MayTrap; break;
        case XIROpcode::BranchIf: effects = effects | XIREffect::ControlFlow | XIREffect::MayTrap; break;
        case XIROpcode::Halt: effects = effects | XIREffect::Terminal | XIREffect::ControlFlow; break;
        default: break;
    }
    return effects;
}

XIRProgramProfile analyzeXIR(std::span<const XIRInstruction> program) {
    XIRProgramProfile profile; profile.instructionCount = program.size(); if (program.empty()) return profile;
    std::vector<bool> branchTargets(program.size(), false); size_t straightLineRun = 0;
    for (const auto& instruction : program) {
        const auto opcode = static_cast<XIROpcode>(instruction.opcode);
        const XIREffect effects = effectsForInstruction(instruction); profile.aggregateEffects = profile.aggregateEffects | effects;
        if (isLoad(opcode)) {
            ++profile.memoryReadOps;
        } else if (isStore(opcode)) {
            ++profile.memoryWriteOps;
        } else {
            switch (opcode) {
                case XIROpcode::Add: case XIROpcode::Subtract: case XIROpcode::BitAnd: case XIROpcode::BitOr: case XIROpcode::BitXor: case XIROpcode::ShiftLeft: case XIROpcode::ShiftRight:
                case XIROpcode::Multiply: case XIROpcode::ShiftRightArithmetic: case XIROpcode::RotateRight32:
                case XIROpcode::FPAdd32: case XIROpcode::FPSub32: case XIROpcode::FPMul32: case XIROpcode::FPDiv32:
                case XIROpcode::FPAdd64: case XIROpcode::FPSub64: case XIROpcode::FPMul64: case XIROpcode::FPDiv64:
                case XIROpcode::FPAdd32Checked: case XIROpcode::FPSub32Checked: case XIROpcode::FPMul32Checked: case XIROpcode::FPDiv32Checked:
                    ++profile.arithmeticOps; break;
                case XIROpcode::SetEqual: case XIROpcode::SetNotEqual: case XIROpcode::SetLessUnsigned: case XIROpcode::SetLessSigned:
                case XIROpcode::CompareEqual:
                    ++profile.predicateOps; break;
                case XIROpcode::BranchIf: ++profile.branchOps; if (instruction.immediate < program.size()) branchTargets[static_cast<size_t>(instruction.immediate)] = true; break;
                case XIROpcode::Halt: ++profile.terminalOps; break;
                case XIROpcode::Nop: case XIROpcode::MoveImmediate: case XIROpcode::Move: break;
                default: ++profile.invalidOpcodes; break;
            }
        }
        ++straightLineRun;
        if (hasEffect(effects, XIREffect::ControlFlow)) { profile.maximumStraightLineRun = std::max(profile.maximumStraightLineRun, straightLineRun); straightLineRun = 0; }
    }
    profile.maximumStraightLineRun = std::max(profile.maximumStraightLineRun, straightLineRun);
    profile.branchTargetCount = static_cast<size_t>(std::count(branchTargets.begin(), branchTargets.end(), true));
    return profile;
}

}  // namespace mosaic::exec
