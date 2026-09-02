/*
 * MosaicXEC — guest-addressed baseline CPU execution
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: correctness-first sparse/MMIO guest-memory execution. Non-memory XIR
 * is delegated one instruction at a time to the existing baseline semantic
 * authority; this file implements only guest-addressed Load/Store operations.
 */
#include <mosaic/exec/XECExecutor.h>

#include <array>
#include <cstring>
#include <limits>
#include <type_traits>

namespace mosaic::exec {
namespace {

[[nodiscard]] bool validRegister(uint32_t index) noexcept {
    return index < 32U;
}

[[nodiscard]] bool checkedAdd(uint64_t base,
                              uint64_t offset,
                              uint64_t& result) noexcept {
    if (offset > std::numeric_limits<uint64_t>::max() - base) return false;
    result = base + offset;
    return true;
}

[[nodiscard]] bool isGuestMemoryOpcode(XIROpcode opcode) noexcept {
    switch (opcode) {
        case XIROpcode::Load8:
        case XIROpcode::Load16:
        case XIROpcode::Load32:
        case XIROpcode::Load8Signed:
        case XIROpcode::Load16Signed:
        case XIROpcode::Load64:
        case XIROpcode::Store8:
        case XIROpcode::Store16:
        case XIROpcode::Store32:
        case XIROpcode::Store64:
            return true;
        default:
            return false;
    }
}

template <typename T>
[[nodiscard]] bool readScalar(const XECGuestMemory& memory,
                              uint64_t address,
                              T& value) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    std::array<std::byte, sizeof(T)> bytes{};
    if (!memory.read(address, bytes)) return false;
    std::memcpy(&value, bytes.data(), sizeof(T));
    return true;
}

template <typename T>
[[nodiscard]] bool writeScalar(const XECGuestMemory& memory,
                               uint64_t address,
                               T value) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    std::array<std::byte, sizeof(T)> bytes{};
    std::memcpy(bytes.data(), &value, sizeof(T));
    return memory.write(address, bytes);
}

[[nodiscard]] bool executeGuestMemoryInstruction(
    const XIRInstruction& op,
    XECGuestMemory memory,
    XECMachineState& state) noexcept {
    const auto opcode = static_cast<XIROpcode>(op.opcode);
    ++state.programCounter;
    ++state.steps;

    if (opcode == XIROpcode::Load8 || opcode == XIROpcode::Load16 ||
        opcode == XIROpcode::Load32 || opcode == XIROpcode::Load8Signed ||
        opcode == XIROpcode::Load16Signed || opcode == XIROpcode::Load64) {
        if (!validRegister(op.destination) || !validRegister(op.source0)) {
            state.status = static_cast<uint32_t>(XECStatus::InvalidRegister);
            return false;
        }

        uint64_t address = 0;
        if (!checkedAdd(state.registers[op.source0], op.immediate, address)) {
            state.status = static_cast<uint32_t>(XECStatus::InvalidMemoryAccess);
            return false;
        }

        switch (opcode) {
            case XIROpcode::Load8: {
                uint8_t value = 0;
                if (!readScalar(memory, address, value)) break;
                state.registers[op.destination] = value;
                return true;
            }
            case XIROpcode::Load16: {
                uint16_t value = 0;
                if (!readScalar(memory, address, value)) break;
                state.registers[op.destination] = value;
                return true;
            }
            case XIROpcode::Load32: {
                uint32_t value = 0;
                if (!readScalar(memory, address, value)) break;
                state.registers[op.destination] = value;
                return true;
            }
            case XIROpcode::Load8Signed: {
                int8_t value = 0;
                if (!readScalar(memory, address, value)) break;
                state.registers[op.destination] = static_cast<uint64_t>(
                    static_cast<int64_t>(value));
                return true;
            }
            case XIROpcode::Load16Signed: {
                int16_t value = 0;
                if (!readScalar(memory, address, value)) break;
                state.registers[op.destination] = static_cast<uint64_t>(
                    static_cast<int64_t>(value));
                return true;
            }
            case XIROpcode::Load64: {
                uint64_t value = 0;
                if (!readScalar(memory, address, value)) break;
                state.registers[op.destination] = value;
                return true;
            }
            default:
                break;
        }

        state.status = static_cast<uint32_t>(XECStatus::InvalidMemoryAccess);
        return false;
    }

    if (!validRegister(op.source0) || !validRegister(op.source1)) {
        state.status = static_cast<uint32_t>(XECStatus::InvalidRegister);
        return false;
    }

    uint64_t address = 0;
    if (!checkedAdd(state.registers[op.source0], op.immediate, address)) {
        state.status = static_cast<uint32_t>(XECStatus::InvalidMemoryAccess);
        return false;
    }

    const uint64_t value = state.registers[op.source1];
    bool written = false;
    switch (opcode) {
        case XIROpcode::Store8:
            written = writeScalar(memory, address, static_cast<uint8_t>(value));
            break;
        case XIROpcode::Store16:
            written = writeScalar(memory, address, static_cast<uint16_t>(value));
            break;
        case XIROpcode::Store32:
            written = writeScalar(memory, address, static_cast<uint32_t>(value));
            break;
        case XIROpcode::Store64:
            written = writeScalar(memory, address, value);
            break;
        default:
            state.status = static_cast<uint32_t>(XECStatus::InvalidOpcode);
            return false;
    }

    if (!written) {
        state.status = static_cast<uint32_t>(XECStatus::InvalidMemoryAccess);
        return false;
    }
    return true;
}

}  // namespace

XECExecutionResult XECCPUExecutor::execute(const XECCompiledProgram& program,
                                           XECGuestMemory memory,
                                           XECMachineState& state,
                                           uint64_t instructionBudget) const {
    if (program.empty() ||
        program.dispatchByPC.size() != program.instructions.size() ||
        program.regionByPC.size() != program.instructions.size()) {
        return {
            .status = XECStatus::BackendFailure,
            .steps = state.steps,
            .diagnostic = "invalid compiled XIR program",
        };
    }
    if (state.status != static_cast<uint32_t>(XECStatus::Running)) {
        const auto status = state.status <= static_cast<uint32_t>(XECStatus::BackendFailure)
            ? static_cast<XECStatus>(state.status)
            : XECStatus::BackendFailure;
        return {
            .status = status,
            .steps = state.steps,
            .diagnostic = "machine state is not runnable",
        };
    }

    uint64_t consumed = 0;
    while (consumed < instructionBudget &&
           state.status == static_cast<uint32_t>(XECStatus::Running)) {
        if (state.programCounter >= program.instructions.size()) {
            state.status = static_cast<uint32_t>(XECStatus::InvalidBranchTarget);
            break;
        }

        const size_t pc = static_cast<size_t>(state.programCounter);
        const auto opcode = static_cast<XIROpcode>(program.instructions[pc].opcode);
        const uint64_t beforeSteps = state.steps;

        if (isGuestMemoryOpcode(opcode)) {
            (void)executeGuestMemoryInstruction(program.instructions[pc], memory, state);
        } else {
            // Reuse the existing baseline semantic authority. A one-instruction
            // budget forces fused/superinstruction paths to scalarize without
            // duplicating ALU, branch, compare or Halt behavior in this file.
            const auto result = execute(
                program, std::span<std::byte>{}, state, 1U);
            if (result.status == XECStatus::BudgetExhausted &&
                state.steps == beforeSteps + 1U) {
                state.status = static_cast<uint32_t>(XECStatus::Running);
            }
        }

        consumed += state.steps - beforeSteps;
    }

    if (state.status == static_cast<uint32_t>(XECStatus::Running))
        state.status = static_cast<uint32_t>(XECStatus::BudgetExhausted);

    const auto status = state.status <= static_cast<uint32_t>(XECStatus::BackendFailure)
        ? static_cast<XECStatus>(state.status)
        : XECStatus::BackendFailure;
    return {
        .status = status,
        .steps = state.steps,
        .diagnostic = {},
    };
}

}  // namespace mosaic::exec
