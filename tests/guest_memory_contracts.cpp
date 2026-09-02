/* MosaicXEC guest-memory execution contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include <mosaic/exec/XECExecutor.h>

using namespace mosaic::exec;

namespace {

XIRInstruction op(XIROpcode opcode,
                  uint32_t dst = 0,
                  uint32_t source0 = 0,
                  uint32_t source1 = 0,
                  uint64_t immediate = 0) {
    return {
        static_cast<uint32_t>(opcode),
        dst,
        source0,
        source1,
        immediate,
    };
}

struct SparseMemory {
    uint64_t base = 0;
    std::array<std::byte, 32> bytes{};
};

bool sparseRead(void* context,
                uint64_t address,
                std::span<std::byte> output) noexcept {
    auto& memory = *static_cast<SparseMemory*>(context);
    if (address < memory.base) return false;
    const uint64_t relative64 = address - memory.base;
    if (relative64 > memory.bytes.size()) return false;
    const size_t relative = static_cast<size_t>(relative64);
    if (output.size() > memory.bytes.size() - relative) return false;
    std::memcpy(output.data(), memory.bytes.data() + relative, output.size());
    return true;
}

bool sparseWrite(void* context,
                 uint64_t address,
                 std::span<const std::byte> input) noexcept {
    auto& memory = *static_cast<SparseMemory*>(context);
    if (address < memory.base) return false;
    const uint64_t relative64 = address - memory.base;
    if (relative64 > memory.bytes.size()) return false;
    const size_t relative = static_cast<size_t>(relative64);
    if (input.size() > memory.bytes.size() - relative) return false;
    std::memcpy(memory.bytes.data() + relative, input.data(), input.size());
    return true;
}

XECCompiledProgram compileProgram(uint64_t base) {
    const std::array program{
        op(XIROpcode::MoveImmediate, 0, 0, 0, base),
        op(XIROpcode::MoveImmediate, 1, 0, 0, 0xA1B2C3D4U),
        op(XIROpcode::Store32, 0, 0, 1, 4),
        op(XIROpcode::Load32, 2, 0, 0, 4),
        op(XIROpcode::Load8, 3, 0, 0, 5),
        op(XIROpcode::Halt),
    };

    XECCompiledProgram compiled;
    std::string diagnostic;
    assert(XECCompiler::compile(program, compiled, diagnostic));
    assert(diagnostic.empty());
    return compiled;
}

XECCompiledProgram compileMixedProgram(uint64_t base) {
    const std::array program{
        op(XIROpcode::MoveImmediate, 0, 0, 0, base),
        op(XIROpcode::MoveImmediate, 1, 0, 0, 0x10U),
        op(XIROpcode::Store32, 0, 0, 1, 0),
        op(XIROpcode::Load32, 2, 0, 0, 0),
        op(XIROpcode::MoveImmediate, 3, 0, 0, 5U),
        op(XIROpcode::Add, 4, 2, 3),
        op(XIROpcode::MoveImmediate, 5, 0, 0, 0x15U),
        op(XIROpcode::CompareEqual, 0, 4, 5),
        op(XIROpcode::BranchIf, 0, 0, 0, 10U),
        op(XIROpcode::MoveImmediate, 6, 0, 0, 0xDEADU),
        op(XIROpcode::Load8, 7, 0, 0, 0),
        op(XIROpcode::Halt),
    };

    XECCompiledProgram compiled;
    std::string diagnostic;
    assert(XECCompiler::compile(program, compiled, diagnostic));
    assert(diagnostic.empty());
    return compiled;
}

}  // namespace

int main() {
    XECCPUExecutor executor;

    // Direct aperture: guest addresses do not need to be zero-based. This path
    // must remain callback-free and preserve the same little-endian XIR memory
    // semantics as the original contiguous executor.
    std::array<std::byte, 32> aperture{};
    auto directProgram = compileProgram(0x10000000ULL);
    XECMachineState directState{};
    const auto directResult = executor.execute(
        directProgram,
        xecContiguousGuestMemory(aperture, 0x10000000ULL),
        directState,
        32);
    assert(directResult.status == XECStatus::Halted);
    assert(directState.registers[2] == 0xA1B2C3D4U);
    assert(directState.registers[3] == 0xC3U);
    uint32_t directStored = 0;
    std::memcpy(&directStored, aperture.data() + 4, sizeof(directStored));
    assert(directStored == 0xA1B2C3D4U);

    // Sparse callback path: emulators can own page tables, permissions and MMIO
    // without exposing process-global state or flattening the guest address space.
    SparseMemory sparse{.base = 0x80000000ULL};
    auto sparseProgram = compileProgram(sparse.base);
    XECGuestMemory sparseView{
        .userContext = &sparse,
        .readFallback = sparseRead,
        .writeFallback = sparseWrite,
    };
    XECMachineState sparseState{};
    const auto sparseResult = executor.execute(
        sparseProgram, sparseView, sparseState, 32);
    assert(sparseResult.status == XECStatus::Halted);
    assert(sparseState.registers[2] == 0xA1B2C3D4U);
    assert(sparseState.registers[3] == 0xC3U);

    // Alternate between the new guest-memory handler and the existing baseline
    // semantic authority. Compare/Branch must preserve predicate state and jump
    // over the poisoned register write before execution re-enters guest memory.
    auto mixedProgram = compileMixedProgram(sparse.base);
    XECMachineState mixedState{};
    const auto mixedResult = executor.execute(
        mixedProgram, sparseView, mixedState, 32);
    assert(mixedResult.status == XECStatus::Halted);
    assert(mixedState.registers[2] == 0x10U);
    assert(mixedState.registers[4] == 0x15U);
    assert(mixedState.registers[6] == 0U);
    assert(mixedState.registers[7] == 0x10U);
    assert(mixedState.predicate == 1U);
    assert(mixedState.steps == 11U);
    assert(mixedState.programCounter == 12U);

    // Missing mappings fail closed at the exact memory instruction.
    auto invalidProgram = compileProgram(0x90000000ULL);
    XECMachineState invalidState{};
    const auto invalidResult = executor.execute(
        invalidProgram, sparseView, invalidState, 32);
    assert(invalidResult.status == XECStatus::InvalidMemoryAccess);
    assert(invalidState.programCounter == 3U);
    assert(invalidState.steps == 3U);

    return 0;
}
