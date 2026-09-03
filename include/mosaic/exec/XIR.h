/*
 * MosaicXEC — XEC Intermediate Representation
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: stable, fixed-width execution ABI shared by MosaicXEC frontends and
 * CPU/accelerator execution tiers. XIR is data and is never mapped as CPU
 * executable memory.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <type_traits>

namespace mosaic::exec {

enum class XIROpcode : uint32_t {
    Nop = 0,
    MoveImmediate,
    Move,
    Add,
    Subtract,
    BitAnd,
    BitOr,
    BitXor,
    ShiftLeft,
    ShiftRight,
    Load64,
    Store64,
    CompareEqual,
    BranchIf,
    Halt,

    // Guest-neutral scalar primitives appended after the original ABI range so
    // existing opcode numbers remain stable for persisted XIR artifacts.
    Load8,
    Load16,
    Load32,
    Load8Signed,
    Load16Signed,
    Store8,
    Store16,
    Store32,
    Multiply,
    // Signed arithmetic shift of the full 64-bit XIR register value. Frontends
    // for narrower guests are responsible for width normalization.
    ShiftRightArithmetic,
    // Rotate the low 32 bits right by (rhs & 31), zero-extending the result.
    RotateRight32,
    SetEqual,
    SetNotEqual,
    SetLessUnsigned,
    SetLessSigned,

    // Guest-neutral scalar IEEE-754 default-profile operations. FP32 consumes
    // and produces the low 32 raw bits of an XIR register; FP64 consumes the
    // complete 64-bit raw value. The immediate field is reserved and must be 0.
    FPAdd32,
    FPSub32,
    FPMul32,
    FPDiv32,
    FPAdd64,
    FPSub64,
    FPMul64,
    FPDiv64,

    // Correctness-profile binary32 operations for frontends that also need IEEE
    // cumulative exception state. Result bits are written to `destination`.
    // `immediate & 31` names a second XIR register whose low exception-mask
    // bits are OR-accumulated, making several guest FP instructions share one
    // block-local sticky-status register without extending XECMachineState.
    // All other immediate bits are reserved and must be zero.
    //
    // Profile: round-to-nearest/ties-to-even, gradual underflow, no default-NaN
    // substitution, no traps. This matches the architectural IEEE default
    // environment and is intentionally narrower than any guest FP control word.
    FPAdd32Checked,
    FPSub32Checked,
    FPMul32Checked,
    FPDiv32Checked,
};

struct XIRInstruction {
    uint32_t opcode = 0;
    uint32_t destination = 0;
    uint32_t source0 = 0;
    uint32_t source1 = 0;
    uint64_t immediate = 0;

    [[nodiscard]] bool operator==(const XIRInstruction&) const noexcept = default;
};

static_assert(std::is_trivially_copyable_v<XIRInstruction>);
static_assert(std::is_standard_layout_v<XIRInstruction>);
static_assert(sizeof(XIRInstruction) == 24, "XIR instruction ABI changed");
static_assert(alignof(XIRInstruction) == 8, "XIR instruction alignment changed");

enum class XECStatus : uint32_t {
    Running = 0,
    Halted,
    BudgetExhausted,
    InvalidOpcode,
    InvalidRegister,
    InvalidMemoryAccess,
    InvalidBranchTarget,
    BackendUnavailable,
    BackendFailure,
};

struct XECMachineState {
    uint64_t registers[32] = {};
    uint64_t programCounter = 0;
    uint64_t steps = 0;
    uint32_t predicate = 0;
    uint32_t status = static_cast<uint32_t>(XECStatus::Running);
};

static_assert(std::is_trivially_copyable_v<XECMachineState>);
static_assert(std::is_standard_layout_v<XECMachineState>);
static_assert(sizeof(XECMachineState) == 280, "XEC machine-state ABI changed");
static_assert(alignof(XECMachineState) == 8, "XEC machine-state alignment changed");

struct XECExecutionRequest {
    std::span<const XIRInstruction> program;
    std::span<std::byte> memory;
    XECMachineState* state = nullptr;
    uint64_t instructionBudget = 100'000;
};

struct XECExecutionResult {
    XECStatus status = XECStatus::BackendUnavailable;
    uint64_t steps = 0;
    std::string diagnostic;

    [[nodiscard]] bool completed() const noexcept {
        return status == XECStatus::Halted;
    }
};

}  // namespace mosaic::exec
