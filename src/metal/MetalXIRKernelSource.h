/* Internal Metal XIR kernel source. SPDX-License-Identifier: AGPL-3.0-only */
#pragma once

#include "MetalXIRSharedSource.h"

namespace mosaic::gpuexec::detail {

inline constexpr const char* kPersistentXIRKernelSource =
MOSAIC_METAL_XIR_SHARED_TYPES
MOSAIC_METAL_XIR_MEMORY_HELPERS
R"METAL(
enum Status : uint {
    Running = 0,
    Halted = 1,
    BudgetExhausted = 2,
    InvalidOpcode = 3,
    InvalidRegister = 4,
    InvalidMemoryAccess = 5,
    InvalidBranchTarget = 6,
};

inline bool valid_register(uint index) { return index < 32; }

kernel void mosaic_xec_persistent(device const XIRInstruction* program [[buffer(0)]],
                                  device XECMachineState* state [[buffer(1)]],
                                  device uchar* memory [[buffer(2)]],
                                  constant ulong& operationCount [[buffer(3)]],
                                  constant ulong& memorySize [[buffer(4)]],
                                  constant ulong& instructionBudget [[buffer(5)]],
                                  uint gid [[thread_position_in_grid]]) {
    if (gid != 0 || state->status != Running) return;

    ulong executed = 0;
    while (executed < instructionBudget) {
        const ulong pc = state->programCounter;
        if (pc >= operationCount) {
            state->status = InvalidBranchTarget;
            return;
        }

        const XIRInstruction op = program[pc];
        state->programCounter = pc + 1;
        ++state->steps;
        ++executed;

        switch (op.opcode) {
            case 0: break;
            case 1:
                if (!valid_register(op.destination)) { state->status = InvalidRegister; return; }
                state->registers[op.destination] = op.immediate;
                break;
            case 2:
                if (!valid_register(op.destination) || !valid_register(op.source0)) {
                    state->status = InvalidRegister; return;
                }
                state->registers[op.destination] = state->registers[op.source0];
                break;
            case 3: case 4: case 5: case 6: case 7: case 8: case 9: {
                if (!valid_register(op.destination) || !valid_register(op.source0) ||
                    !valid_register(op.source1)) { state->status = InvalidRegister; return; }
                const ulong lhs = state->registers[op.source0];
                const ulong rhs = state->registers[op.source1];
                if (op.opcode == 3) state->registers[op.destination] = lhs + rhs;
                else if (op.opcode == 4) state->registers[op.destination] = lhs - rhs;
                else if (op.opcode == 5) state->registers[op.destination] = lhs & rhs;
                else if (op.opcode == 6) state->registers[op.destination] = lhs | rhs;
                else if (op.opcode == 7) state->registers[op.destination] = lhs ^ rhs;
                else if (op.opcode == 8) state->registers[op.destination] = lhs << (rhs & 63);
                else state->registers[op.destination] = lhs >> (rhs & 63);
                break;
            }
            case 10: {
                if (!valid_register(op.destination) || !valid_register(op.source0)) {
                    state->status = InvalidRegister; return;
                }
                const ulong base = state->registers[op.source0];
                const ulong address = base + op.immediate;
                if (address < base || !xec_valid_u64_range(address, memorySize)) {
                    state->status = InvalidMemoryAccess; return;
                }
                state->registers[op.destination] = xec_load_u64(memory, address);
                break;
            }
            case 11: {
                if (!valid_register(op.source0) || !valid_register(op.source1)) {
                    state->status = InvalidRegister; return;
                }
                const ulong base = state->registers[op.source0];
                const ulong address = base + op.immediate;
                if (address < base || !xec_valid_u64_range(address, memorySize)) {
                    state->status = InvalidMemoryAccess; return;
                }
                xec_store_u64(memory, address, state->registers[op.source1]);
                break;
            }
            case 12:
                if (!valid_register(op.source0) || !valid_register(op.source1)) {
                    state->status = InvalidRegister; return;
                }
                state->predicate = state->registers[op.source0] == state->registers[op.source1];
                break;
            case 13:
                if (state->predicate != 0) {
                    if (op.immediate >= operationCount) { state->status = InvalidBranchTarget; return; }
                    state->programCounter = op.immediate;
                }
                break;
            case 14:
                state->status = Halted;
                return;
            default:
                state->status = InvalidOpcode;
                return;
        }
    }

    if (state->status == Running) state->status = BudgetExhausted;
}
)METAL";

}  // namespace mosaic::gpuexec::detail
