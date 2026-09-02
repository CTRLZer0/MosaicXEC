/* MosaicXEC JIT bridge program contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstdint>
#include <vector>

#include <mosaic/exec/XECJITBridge.h>

namespace {
MosaicXECXIRInstruction op(uint32_t code, uint32_t d, uint32_t a, uint32_t b) {
    return {code, d, a, b, 0};
}

std::vector<MosaicXECXIRInstruction> makeRecurrence() {
    std::vector<MosaicXECXIRInstruction> source;
    source.reserve(256);
    for (uint32_t i = 0; i < 32; ++i) {
        source.push_back(op(MOSAIC_XIR_ADD, 2, 0, 1));
        source.push_back(op(MOSAIC_XIR_BIT_XOR, 3, 2, 1));
        source.push_back(op(MOSAIC_XIR_SHIFT_LEFT, 4, 3, 1));
        source.push_back(op(MOSAIC_XIR_BIT_OR, 5, 4, 2));
        source.push_back(op(MOSAIC_XIR_SUBTRACT, 6, 5, 1));
        source.push_back(op(MOSAIC_XIR_BIT_AND, 7, 6, 0));
        source.push_back(op(MOSAIC_XIR_ADD, 0, 7, 2));
        source.push_back(op(MOSAIC_XIR_BIT_XOR, 1, 1, 0));
    }
    return source;
}

void executeReference(uint64_t& r0, uint64_t& r1) {
    for (uint32_t i = 0; i < 32; ++i) {
        const uint64_t r2 = r0 + r1;
        const uint64_t r3 = r2 ^ r1;
        const uint64_t r4 = r3 << (r1 & 63U);
        const uint64_t r5 = r4 | r2;
        const uint64_t r6 = r5 - r1;
        const uint64_t r7 = r6 & r0;
        r0 = r7 + r2;
        r1 ^= r0;
    }
}
}

int main() {
    assert(MosaicXECJITActivate() == 1);
    assert(MosaicXECJITIsActive() == 1);

    const auto source = makeRecurrence();
    MosaicXECJITProgramHandle handle = 0;
    MosaicXECPreparedProgramStats stats{};
    assert(MosaicXECJITPublishXIR(
        source.data(), source.size(), 0x3U, &handle, &stats) == 1);
    assert(handle != 0);
    assert(stats.source_instructions == 256);
    assert(stats.optimized_fast_operations == 256);
    assert(stats.canonical_covered_operations == 256);
    assert(stats.canonical_enabled_regions == 1);
    assert(stats.trace_fast_instructions == 0);
    assert(stats.prepared_trace_segments == 1);
    assert(stats.trace_resident_register_mask == 0x3U);
    assert(stats.elided_instructions == 0);
    assert(stats.folded_instructions == 0);

    constexpr uintptr_t guestBase = 0x100000U;
    constexpr size_t guestLength = 0x1000U;
    MosaicXECJITMutation registered{};
    assert(MosaicXECJITRegister(
        reinterpret_cast<void*>(guestBase), guestLength,
        MOSAIC_XEC_GUEST_PROT_READ | MOSAIC_XEC_GUEST_PROT_EXEC,
        &registered) == 1);
    assert(registered.generation != 0);
    assert(MosaicXECJITBindProgram(
        handle, reinterpret_cast<const void*>(guestBase + 0x20U)) == 1);

    uint64_t expected0 = 0x123456789ULL;
    uint64_t expected1 = 0xfedcba987ULL;
    executeReference(expected0, expected1);

    MosaicXECMachineState state{};
    state.registers[0] = 0x123456789ULL;
    state.registers[1] = 0xfedcba987ULL;
    state.status = MOSAIC_XEC_STATUS_RUNNING;
    MosaicXECExecutionTelemetry telemetry{};
    std::array<unsigned char, 1> memory{};
    assert(MosaicXECJITExecuteProgram(
        handle, memory.data(), memory.size(), &state, 256, &telemetry) == 1);
    assert(state.status == MOSAIC_XEC_STATUS_BUDGET_EXHAUSTED);
    assert(state.registers[0] == expected0);
    assert(state.registers[1] == expected1);
    assert(state.steps == 256);
    assert(telemetry.tier == MOSAIC_XEC_EXEC_TIER_CANONICAL_AOT);
    assert(telemetry.canonical_instructions == 256);
    assert(telemetry.trace_fast_instructions == 0);
    assert(telemetry.fallback_instructions == 0);
    assert(telemetry.canonical_entries == 1);
    assert(telemetry.resident_register_mask == 0x3U);
    assert(telemetry.resident_flushes == 1);

    // Dirty guest code must invalidate the bound prepared handle automatically.
    MosaicXECJITMutation dirty{};
    assert(MosaicXECJITMarkDirty(
        reinterpret_cast<void*>(guestBase + 0x100U), 0x20U, &dirty) == 1);
    assert(dirty.generation != registered.generation);
    state.status = MOSAIC_XEC_STATUS_RUNNING;
    assert(MosaicXECJITExecuteProgram(
        handle, memory.data(), memory.size(), &state, 256, &telemetry) == 0);

    // Protection changes are generation changes too: overlapping bound
    // programs must be removed even when no guest bytes were dirtied.
    MosaicXECJITProgramHandle protectedHandle = 0;
    assert(MosaicXECJITPublishXIR(
        source.data(), source.size(), 0x3U, &protectedHandle, nullptr) == 1);
    assert(MosaicXECJITBindProgram(
        protectedHandle, reinterpret_cast<const void*>(guestBase + 0x20U)) == 1);
    MosaicXECJITMutation protectionChange{};
    assert(MosaicXECJITProtect(
        reinterpret_cast<void*>(guestBase), guestLength,
        MOSAIC_XEC_GUEST_PROT_READ, &protectionChange) == 1);
    assert(protectionChange.generation != protectionChange.previous_generation);
    state.status = MOSAIC_XEC_STATUS_RUNNING;
    assert(MosaicXECJITExecuteProgram(
        protectedHandle, memory.data(), memory.size(), &state, 256, nullptr) == 0);

    MosaicXECJITMutation restoreProtection{};
    assert(MosaicXECJITProtect(
        reinterpret_cast<void*>(guestBase), guestLength,
        MOSAIC_XEC_GUEST_PROT_READ | MOSAIC_XEC_GUEST_PROT_EXEC,
        &restoreProtection) == 1);

    // Unbound programs remain available for embeddings that own invalidation.
    MosaicXECJITProgramHandle unbound = 0;
    assert(MosaicXECJITPublishXIR(
        source.data(), source.size(), 0x3U, &unbound, nullptr) == 1);
    assert(unbound != 0);
    MosaicXECMachineState unboundState{};
    unboundState.registers[0] = 7;
    unboundState.registers[1] = 19;
    unboundState.status = MOSAIC_XEC_STATUS_RUNNING;
    assert(MosaicXECJITExecuteProgram(
        unbound, memory.data(), memory.size(), &unboundState, 256, nullptr) == 1);
    assert(MosaicXECJITReleaseProgram(unbound) == 1);

    MosaicXECJITProgramHandle unregisterHandle = 0;
    assert(MosaicXECJITPublishXIR(
        source.data(), source.size(), 0x3U, &unregisterHandle, nullptr) == 1);
    assert(MosaicXECJITBindProgram(
        unregisterHandle, reinterpret_cast<const void*>(guestBase + 0x20U)) == 1);
    assert(MosaicXECJITUnregister(
        reinterpret_cast<void*>(guestBase), guestLength) == 1);
    state.status = MOSAIC_XEC_STATUS_RUNNING;
    assert(MosaicXECJITExecuteProgram(
        unregisterHandle, memory.data(), memory.size(), &state, 256, nullptr) == 0);
    MosaicXECJITDeactivate();
    assert(MosaicXECJITIsActive() == 0);
    return 0;
}
