/*
 * Mosaic — XEC CPU execution tier
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: CPU implementation of XIR execution, bounded superinstructions and
 * predecoded straight-line regions. Pure regions hoist validation and machine
 * bookkeeping out of the per-XIR path. Fully constant pure regions collapse to
 * final register patches. No runtime CPU machine code is generated.
 * Changelog:
 * - 2026-09-03: generalize checked FP32 binary execution for guest workloads.
 * - 2026-09-03: add checked FP32 addition with sticky IEEE status output.
 * - 2026-09-03: add guest-neutral scalar FP32/FP64 correctness execution.
 * - 2026-09-02: add exact scalar semantics for guest-neutral narrow memory,
 *   multiply, arithmetic shift, rotate and value-producing compare primitives.
 * - 2026-09-01: add validated pure-region fusion and constant-region collapse.
 * - 2026-09-01: generalize signed superinstructions across ALU, memory and compare/branch families.
 * - 2026-08-31: initial scalar and two three-op superinstruction paths.
 */
#include <mosaic/exec/XECExecutor.h>

#include <array>
#include <cstring>
#include <limits>
#include <type_traits>
#include <vector>

#include <mosaic/exec/XECScalarFP.h>
#include <mosaic/exec/XIRAnalysis.h>

namespace mosaic::exec {
namespace {

constexpr uint32_t kRegisterCount = 32;
constexpr size_t kMinimumPureRegionLength = 4;

[[nodiscard]] bool validRegister(uint32_t index) noexcept {
    return index < kRegisterCount;
}

[[nodiscard]] bool addAddress(uint64_t base, uint64_t offset, uint64_t& result) noexcept {
    if (offset > std::numeric_limits<uint64_t>::max() - base) return false;
    result = base + offset;
    return true;
}

[[nodiscard]] bool validMemoryRange(uint64_t address,
                                    size_t memorySize,
                                    size_t width) noexcept {
    if (address > memorySize) return false;
    return memorySize - static_cast<size_t>(address) >= width;
}

template <typename T>
[[nodiscard]] T loadScalar(std::span<const std::byte> memory, uint64_t address) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    T value{};
    std::memcpy(&value, memory.data() + static_cast<size_t>(address), sizeof(T));
    return value;
}

template <typename T>
void storeScalar(std::span<std::byte> memory, uint64_t address, T value) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    std::memcpy(memory.data() + static_cast<size_t>(address), &value, sizeof(T));
}

[[nodiscard]] uint64_t load64(std::span<const std::byte> memory, uint64_t address) noexcept {
    return loadScalar<uint64_t>(memory, address);
}

void store64(std::span<std::byte> memory, uint64_t address, uint64_t value) noexcept {
    storeScalar<uint64_t>(memory, address, value);
}

[[nodiscard]] XECStatus statusFromState(const XECMachineState& state) noexcept {
    if (state.status <= static_cast<uint32_t>(XECStatus::BackendFailure))
        return static_cast<XECStatus>(state.status);
    return XECStatus::BackendFailure;
}

void setStatus(XECMachineState& state, XECStatus status) noexcept {
    state.status = static_cast<uint32_t>(status);
}

void beginInstruction(XECMachineState& state, uint64_t pc) noexcept {
    state.programCounter = pc + 1;
    ++state.steps;
}

[[nodiscard]] bool isOpcode(const XIRInstruction& instruction, XIROpcode opcode) noexcept {
    return instruction.opcode == static_cast<uint32_t>(opcode);
}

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

[[nodiscard]] bool isPureRegionOpcode(XIROpcode opcode) noexcept {
    return opcode == XIROpcode::Nop || opcode == XIROpcode::MoveImmediate ||
           opcode == XIROpcode::Move || isBinaryALU(opcode);
}

[[nodiscard]] uint64_t executeBinaryALU(XIROpcode opcode,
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

[[nodiscard]] uint64_t executeGuestBinary(XIROpcode opcode,
                                          uint64_t lhs,
                                          uint64_t rhs) noexcept {
    switch (opcode) {
        case XIROpcode::Multiply:
            return lhs * rhs;
        case XIROpcode::ShiftRightArithmetic:
            return static_cast<uint64_t>(static_cast<int64_t>(lhs) >> (rhs & 63U));
        case XIROpcode::RotateRight32: {
            const uint32_t value = static_cast<uint32_t>(lhs);
            const uint32_t shift = static_cast<uint32_t>(rhs) & 31U;
            if (shift == 0) return value;
            return static_cast<uint32_t>((value >> shift) | (value << (32U - shift)));
        }
        case XIROpcode::SetEqual:
            return lhs == rhs ? 1U : 0U;
        case XIROpcode::SetNotEqual:
            return lhs != rhs ? 1U : 0U;
        case XIROpcode::SetLessUnsigned:
            return lhs < rhs ? 1U : 0U;
        case XIROpcode::SetLessSigned:
            return static_cast<int64_t>(lhs) < static_cast<int64_t>(rhs) ? 1U : 0U;
        default:
            return 0;
    }
}

[[nodiscard]] uint64_t executeScalarFP(XIROpcode opcode,
                                       uint64_t lhs,
                                       uint64_t rhs) noexcept {
    switch (opcode) {
        case XIROpcode::FPAdd32:
            return XECScalarFP::add32(static_cast<uint32_t>(lhs), static_cast<uint32_t>(rhs));
        case XIROpcode::FPSub32:
            return XECScalarFP::sub32(static_cast<uint32_t>(lhs), static_cast<uint32_t>(rhs));
        case XIROpcode::FPMul32:
            return XECScalarFP::mul32(static_cast<uint32_t>(lhs), static_cast<uint32_t>(rhs));
        case XIROpcode::FPDiv32:
            return XECScalarFP::div32(static_cast<uint32_t>(lhs), static_cast<uint32_t>(rhs));
        case XIROpcode::FPAdd64:
            return XECScalarFP::add64(lhs, rhs);
        case XIROpcode::FPSub64:
            return XECScalarFP::sub64(lhs, rhs);
        case XIROpcode::FPMul64:
            return XECScalarFP::mul64(lhs, rhs);
        case XIROpcode::FPDiv64:
            return XECScalarFP::div64(lhs, rhs);
        default:
            return 0;
    }
}

[[nodiscard]] XECCheckedFP32Result executeCheckedFP32(XIROpcode opcode,
                                                       uint64_t lhs,
                                                       uint64_t rhs) noexcept {
    const auto a = static_cast<uint32_t>(lhs);
    const auto b = static_cast<uint32_t>(rhs);
    switch (opcode) {
        case XIROpcode::FPAdd32Checked: return XECScalarFP::add32Checked(a, b);
        case XIROpcode::FPSub32Checked: return XECScalarFP::sub32Checked(a, b);
        case XIROpcode::FPMul32Checked: return XECScalarFP::mul32Checked(a, b);
        case XIROpcode::FPDiv32Checked: return XECScalarFP::div32Checked(a, b);
        default: return {};
    }
}

[[nodiscard]] const char* validationDiagnostic(XIRValidationError error) noexcept {
    switch (error) {
        case XIRValidationError::None: return "";
        case XIRValidationError::EmptyProgram: return "XIR program is empty";
        case XIRValidationError::InvalidOpcode: return "XIR program contains an invalid opcode";
        case XIRValidationError::InvalidRegister: return "XIR program contains an invalid register";
        case XIRValidationError::InvalidBranchTarget: return "XIR program contains an invalid branch target";
        case XIRValidationError::InvalidImmediate: return "XIR program contains an invalid reserved immediate";
    }
    return "XIR validation failed";
}

[[nodiscard]] uint8_t dispatchLength(XECDispatchKind kind) noexcept {
    switch (kind) {
        case XECDispatchKind::MovePairBinary:
        case XECDispatchKind::LoadBinaryStore:
            return 3;
        case XECDispatchKind::CompareBranch:
            return 2;
        case XECDispatchKind::Scalar:
        case XECDispatchKind::PureRegion:
        case XECDispatchKind::ConstantRegion:
            return 1;
    }
    return 1;
}

[[nodiscard]] bool evaluateConstantRegion(
    std::span<const XIRInstruction> source,
    std::array<bool, kRegisterCount>& known,
    std::array<uint64_t, kRegisterCount>& values,
    uint32_t& writtenMask) noexcept {
    known.fill(false);
    values.fill(0);
    writtenMask = 0;

    for (const auto& instruction : source) {
        const auto opcode = static_cast<XIROpcode>(instruction.opcode);
        switch (opcode) {
            case XIROpcode::Nop:
                break;
            case XIROpcode::MoveImmediate:
                known[instruction.destination] = true;
                values[instruction.destination] = instruction.immediate;
                writtenMask |= uint32_t{1} << instruction.destination;
                break;
            case XIROpcode::Move:
                known[instruction.destination] = known[instruction.source0];
                if (known[instruction.destination])
                    values[instruction.destination] = values[instruction.source0];
                writtenMask |= uint32_t{1} << instruction.destination;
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
                    values[instruction.destination] = executeBinaryALU(
                        opcode, values[instruction.source0], values[instruction.source1]);
                }
                writtenMask |= uint32_t{1} << instruction.destination;
                break;
            default:
                return false;
        }
    }

    for (uint32_t reg = 0; reg < kRegisterCount; ++reg) {
        if ((writtenMask & (uint32_t{1} << reg)) != 0 && !known[reg])
            return false;
    }
    return true;
}

void appendFastOperations(std::span<const XIRInstruction> source,
                          std::vector<XECFastOperation>& operations) {
    operations.reserve(operations.size() + source.size());
    for (const auto& instruction : source) {
        if (isOpcode(instruction, XIROpcode::Nop)) continue;
        operations.push_back({
            .immediate = instruction.immediate,
            .opcode = static_cast<uint8_t>(instruction.opcode),
            .destination = static_cast<uint8_t>(instruction.destination),
            .source0 = static_cast<uint8_t>(instruction.source0),
            .source1 = static_cast<uint8_t>(instruction.source1),
        });
    }
}

void executePureRegion(const XECCompiledProgram& program,
                       const XECCompiledRegion& region,
                       XECMachineState& state) noexcept {
    uint64_t* const registers = state.registers;
    const auto* operation = program.fastOperations.data() + region.operationOffset;
    const auto* const end = operation + region.operationCount;

    for (; operation != end; ++operation) {
        switch (static_cast<XIROpcode>(operation->opcode)) {
            case XIROpcode::MoveImmediate:
                registers[operation->destination] = operation->immediate;
                break;
            case XIROpcode::Move:
                registers[operation->destination] = registers[operation->source0];
                break;
            case XIROpcode::Add:
                registers[operation->destination] =
                    registers[operation->source0] + registers[operation->source1];
                break;
            case XIROpcode::Subtract:
                registers[operation->destination] =
                    registers[operation->source0] - registers[operation->source1];
                break;
            case XIROpcode::BitAnd:
                registers[operation->destination] =
                    registers[operation->source0] & registers[operation->source1];
                break;
            case XIROpcode::BitOr:
                registers[operation->destination] =
                    registers[operation->source0] | registers[operation->source1];
                break;
            case XIROpcode::BitXor:
                registers[operation->destination] =
                    registers[operation->source0] ^ registers[operation->source1];
                break;
            case XIROpcode::ShiftLeft:
                registers[operation->destination] =
                    registers[operation->source0] << (registers[operation->source1] & 63U);
                break;
            case XIROpcode::ShiftRight:
                registers[operation->destination] =
                    registers[operation->source0] >> (registers[operation->source1] & 63U);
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
            case XIROpcode::FPAdd32:
            case XIROpcode::FPSub32:
            case XIROpcode::FPMul32:
            case XIROpcode::FPDiv32:
            case XIROpcode::FPAdd64:
            case XIROpcode::FPSub64:
            case XIROpcode::FPMul64:
            case XIROpcode::FPDiv64:
            case XIROpcode::FPAdd32Checked:
            case XIROpcode::FPSub32Checked:
            case XIROpcode::FPMul32Checked:
            case XIROpcode::FPDiv32Checked:
                break;
        }
    }

    state.programCounter = static_cast<uint64_t>(region.startPC) + region.instructionCount;
    state.steps += region.instructionCount;
}

void executeConstantRegion(const XECCompiledProgram& program,
                           const XECCompiledRegion& region,
                           XECMachineState& state) noexcept {
    const auto* patch = program.constantPatches.data() + region.patchOffset;
    const auto* const end = patch + region.patchCount;
    for (; patch != end; ++patch)
        state.registers[patch->index] = patch->value;
    state.programCounter = static_cast<uint64_t>(region.startPC) + region.instructionCount;
    state.steps += region.instructionCount;
}

[[nodiscard]] bool executeScalar(std::span<const XIRInstruction> program,
                                 std::span<std::byte> memory,
                                 XECMachineState& state) {
    const uint64_t pc = state.programCounter;
    if (pc >= program.size()) {
        setStatus(state, XECStatus::InvalidBranchTarget);
        return false;
    }

    const XIRInstruction& op = program[static_cast<size_t>(pc)];
    beginInstruction(state, pc);

    switch (static_cast<XIROpcode>(op.opcode)) {
        case XIROpcode::Nop:
            return true;
        case XIROpcode::MoveImmediate:
            if (!validRegister(op.destination)) {
                setStatus(state, XECStatus::InvalidRegister);
                return false;
            }
            state.registers[op.destination] = op.immediate;
            return true;
        case XIROpcode::Move:
            if (!validRegister(op.destination) || !validRegister(op.source0)) {
                setStatus(state, XECStatus::InvalidRegister);
                return false;
            }
            state.registers[op.destination] = state.registers[op.source0];
            return true;
        case XIROpcode::Add:
        case XIROpcode::Subtract:
        case XIROpcode::BitAnd:
        case XIROpcode::BitOr:
        case XIROpcode::BitXor:
        case XIROpcode::ShiftLeft:
        case XIROpcode::ShiftRight: {
            if (!validRegister(op.destination) || !validRegister(op.source0) ||
                !validRegister(op.source1)) {
                setStatus(state, XECStatus::InvalidRegister);
                return false;
            }
            const auto opcode = static_cast<XIROpcode>(op.opcode);
            state.registers[op.destination] = executeBinaryALU(
                opcode, state.registers[op.source0], state.registers[op.source1]);
            return true;
        }
        case XIROpcode::Multiply:
        case XIROpcode::ShiftRightArithmetic:
        case XIROpcode::RotateRight32:
        case XIROpcode::SetEqual:
        case XIROpcode::SetNotEqual:
        case XIROpcode::SetLessUnsigned:
        case XIROpcode::SetLessSigned: {
            if (!validRegister(op.destination) || !validRegister(op.source0) ||
                !validRegister(op.source1)) {
                setStatus(state, XECStatus::InvalidRegister);
                return false;
            }
            state.registers[op.destination] = executeGuestBinary(
                static_cast<XIROpcode>(op.opcode),
                state.registers[op.source0], state.registers[op.source1]);
            return true;
        }
        case XIROpcode::FPAdd32:
        case XIROpcode::FPSub32:
        case XIROpcode::FPMul32:
        case XIROpcode::FPDiv32:
        case XIROpcode::FPAdd64:
        case XIROpcode::FPSub64:
        case XIROpcode::FPMul64:
        case XIROpcode::FPDiv64: {
            if (!validRegister(op.destination) || !validRegister(op.source0) ||
                !validRegister(op.source1)) {
                setStatus(state, XECStatus::InvalidRegister);
                return false;
            }
            state.registers[op.destination] = executeScalarFP(
                static_cast<XIROpcode>(op.opcode),
                state.registers[op.source0], state.registers[op.source1]);
            return true;
        }
        case XIROpcode::FPAdd32Checked:
        case XIROpcode::FPSub32Checked:
        case XIROpcode::FPMul32Checked:
        case XIROpcode::FPDiv32Checked: {
            const auto statusRegister = static_cast<uint32_t>(op.immediate & 31U);
            if (!validRegister(op.destination) || !validRegister(op.source0) ||
                !validRegister(op.source1) || !validRegister(statusRegister) ||
                statusRegister == op.destination) {
                setStatus(state, XECStatus::InvalidRegister);
                return false;
            }
            const auto checked = executeCheckedFP32(
                static_cast<XIROpcode>(op.opcode),
                state.registers[op.source0], state.registers[op.source1]);
            if (!checked.valid) {
                setStatus(state, XECStatus::BackendFailure);
                return false;
            }
            state.registers[op.destination] = checked.bits;
            state.registers[statusRegister] |= checked.exceptions;
            return true;
        }
        case XIROpcode::Load8:
        case XIROpcode::Load16:
        case XIROpcode::Load32:
        case XIROpcode::Load8Signed:
        case XIROpcode::Load16Signed:
        case XIROpcode::Load64: {
            if (!validRegister(op.destination) || !validRegister(op.source0)) {
                setStatus(state, XECStatus::InvalidRegister);
                return false;
            }
            const auto opcode = static_cast<XIROpcode>(op.opcode);
            size_t width = sizeof(uint64_t);
            if (opcode == XIROpcode::Load8 || opcode == XIROpcode::Load8Signed)
                width = sizeof(uint8_t);
            else if (opcode == XIROpcode::Load16 || opcode == XIROpcode::Load16Signed)
                width = sizeof(uint16_t);
            else if (opcode == XIROpcode::Load32)
                width = sizeof(uint32_t);

            uint64_t address = 0;
            if (!addAddress(state.registers[op.source0], op.immediate, address) ||
                !validMemoryRange(address, memory.size(), width)) {
                setStatus(state, XECStatus::InvalidMemoryAccess);
                return false;
            }

            switch (opcode) {
                case XIROpcode::Load8:
                    state.registers[op.destination] = loadScalar<uint8_t>(memory, address);
                    break;
                case XIROpcode::Load16:
                    state.registers[op.destination] = loadScalar<uint16_t>(memory, address);
                    break;
                case XIROpcode::Load32:
                    state.registers[op.destination] = loadScalar<uint32_t>(memory, address);
                    break;
                case XIROpcode::Load8Signed:
                    state.registers[op.destination] = static_cast<uint64_t>(
                        static_cast<int64_t>(loadScalar<int8_t>(memory, address)));
                    break;
                case XIROpcode::Load16Signed:
                    state.registers[op.destination] = static_cast<uint64_t>(
                        static_cast<int64_t>(loadScalar<int16_t>(memory, address)));
                    break;
                case XIROpcode::Load64:
                    state.registers[op.destination] = load64(memory, address);
                    break;
                default:
                    break;
            }
            return true;
        }
        case XIROpcode::Store8:
        case XIROpcode::Store16:
        case XIROpcode::Store32:
        case XIROpcode::Store64: {
            if (!validRegister(op.source0) || !validRegister(op.source1)) {
                setStatus(state, XECStatus::InvalidRegister);
                return false;
            }
            const auto opcode = static_cast<XIROpcode>(op.opcode);
            size_t width = sizeof(uint64_t);
            if (opcode == XIROpcode::Store8)
                width = sizeof(uint8_t);
            else if (opcode == XIROpcode::Store16)
                width = sizeof(uint16_t);
            else if (opcode == XIROpcode::Store32)
                width = sizeof(uint32_t);

            uint64_t address = 0;
            if (!addAddress(state.registers[op.source0], op.immediate, address) ||
                !validMemoryRange(address, memory.size(), width)) {
                setStatus(state, XECStatus::InvalidMemoryAccess);
                return false;
            }

            const uint64_t value = state.registers[op.source1];
            switch (opcode) {
                case XIROpcode::Store8:
                    storeScalar<uint8_t>(memory, address, static_cast<uint8_t>(value));
                    break;
                case XIROpcode::Store16:
                    storeScalar<uint16_t>(memory, address, static_cast<uint16_t>(value));
                    break;
                case XIROpcode::Store32:
                    storeScalar<uint32_t>(memory, address, static_cast<uint32_t>(value));
                    break;
                case XIROpcode::Store64:
                    store64(memory, address, value);
                    break;
                default:
                    break;
            }
            return true;
        }
        case XIROpcode::CompareEqual:
            if (!validRegister(op.source0) || !validRegister(op.source1)) {
                setStatus(state, XECStatus::InvalidRegister);
                return false;
            }
            state.predicate = state.registers[op.source0] == state.registers[op.source1] ? 1U : 0U;
            return true;
        case XIROpcode::BranchIf:
            if (state.predicate != 0) {
                if (op.immediate >= program.size()) {
                    setStatus(state, XECStatus::InvalidBranchTarget);
                    return false;
                }
                state.programCounter = op.immediate;
            }
            return true;
        case XIROpcode::Halt:
            setStatus(state, XECStatus::Halted);
            return false;
    }
    setStatus(state, XECStatus::InvalidOpcode);
    return false;
}

[[nodiscard]] bool executeMovePairBinary(std::span<const XIRInstruction> program,
                                         XECMachineState& state) {
    const uint64_t pc = state.programCounter;
    const auto& first = program[static_cast<size_t>(pc)];
    const auto& second = program[static_cast<size_t>(pc + 1)];
    const auto& binary = program[static_cast<size_t>(pc + 2)];
    beginInstruction(state, pc);
    state.registers[first.destination] = first.immediate;
    beginInstruction(state, pc + 1);
    state.registers[second.destination] = second.immediate;
    beginInstruction(state, pc + 2);
    const auto opcode = static_cast<XIROpcode>(binary.opcode);
    state.registers[binary.destination] = executeBinaryALU(
        opcode, state.registers[binary.source0], state.registers[binary.source1]);
    return true;
}

[[nodiscard]] bool executeLoadBinaryStore(std::span<const XIRInstruction> program,
                                          std::span<std::byte> memory,
                                          XECMachineState& state) {
    const uint64_t pc = state.programCounter;
    const auto& load = program[static_cast<size_t>(pc)];
    const auto& binary = program[static_cast<size_t>(pc + 1)];
    const auto& store = program[static_cast<size_t>(pc + 2)];
    beginInstruction(state, pc);
    uint64_t loadAddress = 0;
    if (!addAddress(state.registers[load.source0], load.immediate, loadAddress) ||
        !validMemoryRange(loadAddress, memory.size(), sizeof(uint64_t))) {
        setStatus(state, XECStatus::InvalidMemoryAccess);
        return false;
    }
    state.registers[load.destination] = load64(memory, loadAddress);
    beginInstruction(state, pc + 1);
    const auto opcode = static_cast<XIROpcode>(binary.opcode);
    state.registers[binary.destination] = executeBinaryALU(
        opcode, state.registers[binary.source0], state.registers[binary.source1]);
    beginInstruction(state, pc + 2);
    uint64_t storeAddress = 0;
    if (!addAddress(state.registers[store.source0], store.immediate, storeAddress) ||
        !validMemoryRange(storeAddress, memory.size(), sizeof(uint64_t))) {
        setStatus(state, XECStatus::InvalidMemoryAccess);
        return false;
    }
    store64(memory, storeAddress, state.registers[store.source1]);
    return true;
}

[[nodiscard]] bool executeCompareBranch(std::span<const XIRInstruction> program,
                                        XECMachineState& state) {
    const uint64_t pc = state.programCounter;
    const auto& compare = program[static_cast<size_t>(pc)];
    const auto& branch = program[static_cast<size_t>(pc + 1)];
    beginInstruction(state, pc);
    state.predicate = state.registers[compare.source0] == state.registers[compare.source1] ? 1U : 0U;
    beginInstruction(state, pc + 1);
    if (state.predicate != 0)
        state.programCounter = branch.immediate;
    return true;
}

}  // namespace

bool XECCompiler::compile(std::span<const XIRInstruction> source,
                          XECCompiledProgram& output,
                          std::string& diagnostic) {
    output = {};
    diagnostic.clear();
    if (source.size() > std::numeric_limits<uint32_t>::max()) {
        diagnostic = "XIR program exceeds 32-bit program-counter indexing";
        return false;
    }

    const auto validation = validateXIR(source);
    if (!validation.valid()) {
        diagnostic = validationDiagnostic(validation.error);
        return false;
    }

    try {
        output.instructions.assign(source.begin(), source.end());
        output.dispatchByPC.assign(source.size(), XECDispatchKind::Scalar);
        output.regionByPC.assign(source.size(), 0);

        std::vector<bool> branchTarget(source.size(), false);
        for (const auto& instruction : source) {
            if (isOpcode(instruction, XIROpcode::BranchIf))
                branchTarget[static_cast<size_t>(instruction.immediate)] = true;
        }

        for (size_t pc = 0; pc < source.size();) {
            if (isPureRegionOpcode(static_cast<XIROpcode>(source[pc].opcode))) {
                size_t end = pc + 1;
                while (end < source.size() &&
                       !branchTarget[end] &&
                       isPureRegionOpcode(static_cast<XIROpcode>(source[end].opcode))) {
                    ++end;
                }

                const size_t length = end - pc;
                if (length >= kMinimumPureRegionLength) {
                    if (output.regions.size() >= std::numeric_limits<uint32_t>::max()) {
                        diagnostic = "XEC fused-region index capacity reached";
                        output = {};
                        return false;
                    }

                    XECCompiledRegion region;
                    region.startPC = static_cast<uint32_t>(pc);
                    region.instructionCount = static_cast<uint32_t>(length);

                    std::array<bool, kRegisterCount> known{};
                    std::array<uint64_t, kRegisterCount> values{};
                    uint32_t writtenMask = 0;
                    const auto regionSource = source.subspan(pc, length);
                    region.constant = evaluateConstantRegion(
                        regionSource, known, values, writtenMask);

                    if (region.constant) {
                        if (output.constantPatches.size() >
                            std::numeric_limits<uint32_t>::max() - kRegisterCount) {
                            diagnostic = "XEC constant patch capacity reached";
                            output = {};
                            return false;
                        }
                        region.patchOffset = static_cast<uint32_t>(output.constantPatches.size());
                        for (uint32_t reg = 0; reg < kRegisterCount; ++reg) {
                            if ((writtenMask & (uint32_t{1} << reg)) == 0) continue;
                            output.constantPatches.push_back({
                                .value = values[reg],
                                .index = static_cast<uint8_t>(reg),
                            });
                        }
                        region.patchCount = static_cast<uint32_t>(
                            output.constantPatches.size() - region.patchOffset);
                        output.dispatchByPC[pc] = XECDispatchKind::ConstantRegion;
                        ++output.constantRegionCount;
                    } else {
                        if (output.fastOperations.size() >
                            std::numeric_limits<uint32_t>::max() - length) {
                            diagnostic = "XEC predecoded operation capacity reached";
                            output = {};
                            return false;
                        }
                        region.operationOffset = static_cast<uint32_t>(output.fastOperations.size());
                        appendFastOperations(regionSource, output.fastOperations);
                        region.operationCount = static_cast<uint32_t>(
                            output.fastOperations.size() - region.operationOffset);
                        output.dispatchByPC[pc] = XECDispatchKind::PureRegion;
                    }

                    output.regions.push_back(region);
                    output.regionByPC[pc] = static_cast<uint32_t>(output.regions.size());
                    ++output.fusedRegionCount;
                    output.fusedInstructionCount += length;
                    pc = end;
                    continue;
                }
            }

            if (pc + 2 < source.size() && !branchTarget[pc + 1] && !branchTarget[pc + 2]) {
                const auto& a = source[pc];
                const auto& b = source[pc + 1];
                const auto& c = source[pc + 2];
                const auto cOpcode = static_cast<XIROpcode>(c.opcode);
                const auto bOpcode = static_cast<XIROpcode>(b.opcode);
                const bool binaryConsumesMovePair = isBinaryALU(cOpcode) &&
                    ((c.source0 == a.destination && c.source1 == b.destination) ||
                     (c.source0 == b.destination && c.source1 == a.destination));
                if (isOpcode(a, XIROpcode::MoveImmediate) &&
                    isOpcode(b, XIROpcode::MoveImmediate) && binaryConsumesMovePair) {
                    output.dispatchByPC[pc] = XECDispatchKind::MovePairBinary;
                    ++output.superinstructionCount;
                    pc += 3;
                    continue;
                }
                const bool binaryConsumesLoad = isBinaryALU(bOpcode) &&
                    (b.source0 == a.destination || b.source1 == a.destination);
                if (isOpcode(a, XIROpcode::Load64) && binaryConsumesLoad &&
                    isOpcode(c, XIROpcode::Store64) && c.source1 == b.destination) {
                    output.dispatchByPC[pc] = XECDispatchKind::LoadBinaryStore;
                    ++output.superinstructionCount;
                    pc += 3;
                    continue;
                }
            }
            if (pc + 1 < source.size() && !branchTarget[pc + 1] &&
                isOpcode(source[pc], XIROpcode::CompareEqual) &&
                isOpcode(source[pc + 1], XIROpcode::BranchIf)) {
                output.dispatchByPC[pc] = XECDispatchKind::CompareBranch;
                ++output.superinstructionCount;
                pc += 2;
                continue;
            }
            ++pc;
        }
        return true;
    } catch (...) {
        diagnostic = "failed to allocate XEC compiled program";
        output = {};
        return false;
    }
}

XECExecutionResult XECCPUExecutor::execute(const XECCompiledProgram& program,
                                           std::span<std::byte> memory,
                                           XECMachineState& state,
                                           uint64_t instructionBudget) const {
    if (program.empty() ||
        program.dispatchByPC.size() != program.instructions.size() ||
        program.regionByPC.size() != program.instructions.size()) {
        return {.status = XECStatus::BackendFailure, .steps = state.steps,
                .diagnostic = "invalid compiled XIR program"};
    }
    if (statusFromState(state) != XECStatus::Running) {
        return {.status = statusFromState(state), .steps = state.steps,
                .diagnostic = "machine state is not runnable"};
    }

    uint64_t consumed = 0;
    const std::span<const XIRInstruction> instructions(program.instructions);
    while (consumed < instructionBudget && statusFromState(state) == XECStatus::Running) {
        if (state.programCounter >= instructions.size()) {
            setStatus(state, XECStatus::InvalidBranchTarget);
            break;
        }

        const size_t pc = static_cast<size_t>(state.programCounter);
        const XECDispatchKind dispatch = program.dispatchByPC[pc];
        const uint64_t remaining = instructionBudget - consumed;

        if (dispatch == XECDispatchKind::PureRegion ||
            dispatch == XECDispatchKind::ConstantRegion) {
            const uint32_t token = program.regionByPC[pc];
            if (token == 0 || token > program.regions.size()) {
                setStatus(state, XECStatus::BackendFailure);
                break;
            }
            const auto& region = program.regions[token - 1];
            if (region.startPC != pc || region.instructionCount == 0) {
                setStatus(state, XECStatus::BackendFailure);
                break;
            }
            if (remaining >= region.instructionCount) {
                if (dispatch == XECDispatchKind::ConstantRegion)
                    executeConstantRegion(program, region, state);
                else
                    executePureRegion(program, region, state);
                consumed += region.instructionCount;
                continue;
            }
        }

        const uint8_t required = dispatchLength(dispatch);
        const uint64_t beforeSteps = state.steps;
        if (dispatch != XECDispatchKind::Scalar &&
            dispatch != XECDispatchKind::PureRegion &&
            dispatch != XECDispatchKind::ConstantRegion &&
            remaining >= required && pc + required <= instructions.size()) {
            switch (dispatch) {
                case XECDispatchKind::MovePairBinary:
                    (void)executeMovePairBinary(instructions, state);
                    break;
                case XECDispatchKind::LoadBinaryStore:
                    (void)executeLoadBinaryStore(instructions, memory, state);
                    break;
                case XECDispatchKind::CompareBranch:
                    (void)executeCompareBranch(instructions, state);
                    break;
                case XECDispatchKind::Scalar:
                case XECDispatchKind::PureRegion:
                case XECDispatchKind::ConstantRegion:
                    break;
            }
        } else {
            (void)executeScalar(instructions, memory, state);
        }
        consumed += state.steps - beforeSteps;
    }

    if (statusFromState(state) == XECStatus::Running)
        setStatus(state, XECStatus::BudgetExhausted);
    return {.status = statusFromState(state), .steps = state.steps, .diagnostic = {}};
}

}  // namespace mosaic::exec
