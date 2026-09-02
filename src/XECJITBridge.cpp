/*
 * MosaicXEC — JIT compatibility C bridge
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECJITBridge.h>

#include <mosaic/exec/XECExecutionEngine.h>
#include <mosaic/exec/XECVirtualJIT.h>

#include <atomic>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
using namespace mosaic::exec;

struct PreparedProgramRecord {
    std::shared_ptr<const XECPreparedProgram> prepared;
    uintptr_t guestBase = 0;
    size_t guestLength = 0;
    uint64_t guestGeneration = 0;
    bool bound = false;
};

std::atomic<bool> gActive{false};
std::shared_mutex gLifecycleMutex;
XECVirtualJITRegistry gRegistry;
XECExecutionEngine gExecutionEngine;
std::shared_mutex gProgramMutex;
std::unordered_map<MosaicXECJITProgramHandle, PreparedProgramRecord> gPrograms;
std::atomic<uint64_t> gNextProgram{1};
thread_local std::string gLastError;

static_assert(sizeof(MosaicXECXIRInstruction) == sizeof(XIRInstruction));
static_assert(sizeof(MosaicXECMachineState) == sizeof(XECMachineState));

[[nodiscard]] XECGuestProtection fromRaw(uint8_t raw) noexcept {
    XECGuestProtection protection = XECGuestProtection::None;
    if (raw & MOSAIC_XEC_GUEST_PROT_READ)
        protection = protection | XECGuestProtection::Read;
    if (raw & MOSAIC_XEC_GUEST_PROT_WRITE)
        protection = protection | XECGuestProtection::Write;
    if (raw & MOSAIC_XEC_GUEST_PROT_EXEC)
        protection = protection | XECGuestProtection::Execute;
    return protection;
}

[[nodiscard]] uint8_t toRaw(XECGuestProtection protection) noexcept {
    uint8_t raw = 0;
    if (hasProtection(protection, XECGuestProtection::Read))
        raw |= MOSAIC_XEC_GUEST_PROT_READ;
    if (hasProtection(protection, XECGuestProtection::Write))
        raw |= MOSAIC_XEC_GUEST_PROT_WRITE;
    if (hasProtection(protection, XECGuestProtection::Execute))
        raw |= MOSAIC_XEC_GUEST_PROT_EXEC;
    return raw;
}

void exportMutation(const XECVirtualJITMutation& source,
                    MosaicXECJITMutation* destination) noexcept {
    if (destination) {
        *destination = {
            source.base,
            source.length,
            source.previousGeneration,
            source.generation,
        };
    }
}

[[nodiscard]] bool active() {
    if (gActive.load(std::memory_order_acquire))
        return true;
    gLastError = "XEC JIT compatibility is inactive";
    return false;
}

void clearPreparedPrograms() {
    std::unique_lock programLock(gProgramMutex);
    gPrograms.clear();
    gNextProgram.store(1, std::memory_order_release);
    gExecutionEngine.clear();
}

[[nodiscard]] bool rangesOverlap(uintptr_t aBase, size_t aLength,
                                 uintptr_t bBase, size_t bLength) noexcept {
    if (aLength == 0 || bLength == 0)
        return false;
    constexpr uintptr_t kMax = std::numeric_limits<uintptr_t>::max();
    if (aLength > kMax - aBase || bLength > kMax - bBase)
        return false;
    const uintptr_t aEnd = aBase + static_cast<uintptr_t>(aLength);
    const uintptr_t bEnd = bBase + static_cast<uintptr_t>(bLength);
    return aBase < bEnd && bBase < aEnd;
}

void invalidateBoundPrograms(uintptr_t base, size_t length) {
    std::unique_lock programLock(gProgramMutex);
    for (auto it = gPrograms.begin(); it != gPrograms.end();) {
        const auto& record = it->second;
        if (record.bound && rangesOverlap(
                record.guestBase, record.guestLength, base, length)) {
            it = gPrograms.erase(it);
        } else {
            ++it;
        }
    }
}

[[nodiscard]] bool boundRecordStillCurrent(
    const PreparedProgramRecord& record) {
    if (!record.bound)
        return true;
    const auto region = gRegistry.lookup(record.guestBase);
    if (!region || !region->logicallyExecutable())
        return false;
    return region->base == record.guestBase &&
           region->length == record.guestLength &&
           region->generation == record.guestGeneration;
}

[[nodiscard]] MosaicXECJITProgramHandle allocateProgramHandle() noexcept {
    const uint64_t handle = gNextProgram.fetch_add(1, std::memory_order_relaxed);
    return handle == 0 ? 0 : handle;
}

void exportPreparedStats(const XECPreparedProgramStats& source,
                         MosaicXECPreparedProgramStats* destination) noexcept {
    if (!destination)
        return;
    *destination = {
        .source_instructions = source.sourceInstructions,
        .optimized_fast_operations = source.optimizedFastOperations,
        .canonical_covered_operations = source.canonicalCoveredOperations,
        .wave_grouped_operations = source.waveGroupedOperations,
        .trace_fast_instructions = source.traceFastInstructions,
        .elided_instructions = source.elidedInstructions,
        .folded_instructions = source.foldedInstructions,
        .canonical_enabled_regions = source.canonicalEnabledRegions,
        .maximum_parallel_width = source.maximumParallelWidth,
        .prepared_trace_segments = source.preparedTraceSegments,
        .trace_resident_register_mask = source.traceResidentRegisterMask,
        .execution_plan_cache_hit = static_cast<uint8_t>(
            source.executionPlanCacheHit ? 1U : 0U),
    };
}

void exportExecutionTelemetry(const XECPreparedExecutionTelemetry& source,
                              MosaicXECExecutionTelemetry* destination) noexcept {
    if (!destination)
        return;
    *destination = {
        .tier = static_cast<uint8_t>(source.tier),
        .canonical_instructions = source.canonicalInstructions,
        .trace_fast_instructions = source.traceFastInstructions,
        .dispatchless_instructions = source.dispatchlessInstructions,
        .replicated_instructions = source.replicatedInstructions,
        .fallback_instructions = source.fallbackInstructions,
        .canonical_entries = source.canonicalEntries,
        .trace_fast_entries = source.traceFastEntries,
        .dispatchless_entries = source.dispatchlessEntries,
        .replicated_entries = source.replicatedEntries,
        .fallback_segments = source.fallbackSegments,
        .resident_register_mask = source.residentRegisterMask,
        .resident_flushes = source.residentFlushes,
    };
}

}  // namespace

extern "C" int MosaicXECJITActivate(void) {
    std::unique_lock lifecycleLock(gLifecycleMutex);
    gActive.store(false, std::memory_order_release);
    gRegistry.clear();
    clearPreparedPrograms();
    gLastError.clear();
    gActive.store(true, std::memory_order_release);
    return 1;
}

extern "C" void MosaicXECJITDeactivate(void) {
    std::unique_lock lifecycleLock(gLifecycleMutex);
    gActive.store(false, std::memory_order_release);
    gRegistry.clear();
    clearPreparedPrograms();
    gLastError.clear();
}

extern "C" int MosaicXECJITIsActive(void) {
    return gActive.load(std::memory_order_acquire) ? 1 : 0;
}

extern "C" int MosaicXECJITRegister(
    void* base, size_t length, uint8_t protection, MosaicXECJITMutation* mutation) {
    std::shared_lock lifecycleLock(gLifecycleMutex);
    if (!active())
        return 0;
    gLastError.clear();
    XECVirtualJITMutation nativeMutation;
    if (!gRegistry.registerRegion(
            reinterpret_cast<uintptr_t>(base), length, fromRaw(protection),
            nativeMutation, gLastError))
        return 0;
    exportMutation(nativeMutation, mutation);
    return 1;
}

extern "C" int MosaicXECJITProtect(
    void* base, size_t length, uint8_t protection, MosaicXECJITMutation* mutation) {
    std::unique_lock lifecycleLock(gLifecycleMutex);
    if (!active())
        return 0;
    gLastError.clear();
    XECVirtualJITMutation nativeMutation;
    if (!gRegistry.protectRange(
            reinterpret_cast<uintptr_t>(base), length, fromRaw(protection),
            nativeMutation, gLastError))
        return 0;
    if (nativeMutation.generation != nativeMutation.previousGeneration)
        invalidateBoundPrograms(nativeMutation.base, nativeMutation.length);
    exportMutation(nativeMutation, mutation);
    return 1;
}

extern "C" int MosaicXECJITMarkDirty(
    void* base, size_t length, MosaicXECJITMutation* mutation) {
    std::unique_lock lifecycleLock(gLifecycleMutex);
    if (!active())
        return 0;
    gLastError.clear();
    XECVirtualJITMutation nativeMutation;
    if (!gRegistry.markDirty(
            reinterpret_cast<uintptr_t>(base), length, nativeMutation, gLastError))
        return 0;
    invalidateBoundPrograms(nativeMutation.base, nativeMutation.length);
    exportMutation(nativeMutation, mutation);
    return 1;
}

extern "C" int MosaicXECJITUnregister(void* base, size_t length) {
    std::unique_lock lifecycleLock(gLifecycleMutex);
    if (!active())
        return 0;
    gLastError.clear();
    const uintptr_t rawBase = reinterpret_cast<uintptr_t>(base);
    if (!gRegistry.unregisterRange(rawBase, length, gLastError))
        return 0;
    invalidateBoundPrograms(rawBase, length);
    return 1;
}

extern "C" int MosaicXECJITLookup(
    const void* address, MosaicXECJITRegion* region) {
    std::shared_lock lifecycleLock(gLifecycleMutex);
    if (!active() || !address || !region)
        return 0;
    const auto found = gRegistry.lookup(reinterpret_cast<uintptr_t>(address));
    if (!found)
        return 0;
    *region = {
        found->base,
        found->length,
        toRaw(found->guestProtection),
        found->generation,
    };
    return 1;
}

extern "C" uint8_t MosaicXECJITHostProtection(uint8_t guestProtection) {
    uint8_t host = guestProtection & static_cast<uint8_t>(
        MOSAIC_XEC_GUEST_PROT_READ | MOSAIC_XEC_GUEST_PROT_WRITE);
    if (guestProtection & MOSAIC_XEC_GUEST_PROT_EXEC)
        host |= MOSAIC_XEC_GUEST_PROT_READ;
    return host;
}

extern "C" int MosaicXECJITPublishXIR(
    const MosaicXECXIRInstruction* instructions,
    size_t instructionCount,
    uint32_t boundaryLiveRegisterMask,
    MosaicXECJITProgramHandle* program,
    MosaicXECPreparedProgramStats* stats) {
    std::shared_lock lifecycleLock(gLifecycleMutex);
    if (!active())
        return 0;
    if (!instructions || instructionCount == 0 || !program) {
        gLastError = "invalid XIR publish arguments";
        return 0;
    }

    try {
        std::vector<XIRInstruction> source;
        source.reserve(instructionCount);
        for (size_t index = 0; index < instructionCount; ++index) {
            source.push_back({
                .opcode = instructions[index].opcode,
                .destination = instructions[index].destination,
                .source0 = instructions[index].source0,
                .source1 = instructions[index].source1,
                .immediate = instructions[index].immediate,
            });
        }

        auto prepared = std::make_shared<XECPreparedProgram>();
        gLastError.clear();
        if (!gExecutionEngine.prepare(
                source, *prepared, gLastError,
                {.boundaryLiveRegisterMask = boundaryLiveRegisterMask,
                 .enableCanonicalAOT = true,
                 .enableDispatchlessWaves = true,
                 .enablePreparedTraceFastPath = true,
                 .enableTraceRegisterResidency = true,
                 .fallbackSliceInstructions = 64}))
            return 0;

        const MosaicXECJITProgramHandle handle = allocateProgramHandle();
        if (handle == 0) {
            gLastError = "XEC prepared-program handle space exhausted";
            return 0;
        }
        {
            std::unique_lock programLock(gProgramMutex);
            gPrograms.emplace(handle, PreparedProgramRecord{.prepared = prepared});
        }
        *program = handle;
        exportPreparedStats(prepared->stats(), stats);
        return 1;
    } catch (...) {
        gLastError = "failed to allocate XEC prepared program";
        return 0;
    }
}

extern "C" int MosaicXECJITBindProgram(
    MosaicXECJITProgramHandle program, const void* guestAddress) {
    std::shared_lock lifecycleLock(gLifecycleMutex);
    if (!active())
        return 0;
    if (program == 0 || !guestAddress) {
        gLastError = "invalid prepared-program binding arguments";
        return 0;
    }
    const auto region = gRegistry.lookup(reinterpret_cast<uintptr_t>(guestAddress));
    if (!region || !region->logicallyExecutable()) {
        gLastError = "prepared program must bind to a registered executable guest region";
        return 0;
    }
    std::unique_lock programLock(gProgramMutex);
    const auto found = gPrograms.find(program);
    if (found == gPrograms.end()) {
        gLastError = "unknown XEC prepared-program handle";
        return 0;
    }
    found->second.guestBase = region->base;
    found->second.guestLength = region->length;
    found->second.guestGeneration = region->generation;
    found->second.bound = true;
    gLastError.clear();
    return 1;
}

extern "C" int MosaicXECJITExecuteProgram(
    MosaicXECJITProgramHandle program,
    void* memory,
    size_t memorySize,
    MosaicXECMachineState* state,
    uint64_t instructionBudget,
    MosaicXECExecutionTelemetry* telemetry) {
    std::shared_lock lifecycleLock(gLifecycleMutex);
    if (!active())
        return 0;
    if (program == 0 || !state || (!memory && memorySize != 0)) {
        gLastError = "invalid prepared-program execution arguments";
        return 0;
    }

    PreparedProgramRecord record;
    {
        std::shared_lock programLock(gProgramMutex);
        const auto found = gPrograms.find(program);
        if (found == gPrograms.end()) {
            gLastError = "unknown or invalidated XEC prepared-program handle";
            return 0;
        }
        record = found->second;
    }
    if (!boundRecordStillCurrent(record)) {
        std::unique_lock programLock(gProgramMutex);
        gPrograms.erase(program);
        gLastError = "XEC prepared-program binding is stale";
        return 0;
    }

    XECMachineState nativeState{};
    std::memcpy(&nativeState, state, sizeof(nativeState));
    XECPreparedExecutionTelemetry nativeTelemetry;
    const auto result = gExecutionEngine.execute(
        *record.prepared,
        std::span<std::byte>(static_cast<std::byte*>(memory), memorySize),
        nativeState,
        instructionBudget,
        telemetry ? &nativeTelemetry : nullptr);
    std::memcpy(state, &nativeState, sizeof(nativeState));
    if (telemetry)
        exportExecutionTelemetry(nativeTelemetry, telemetry);
    if (result.status == XECStatus::BackendFailure ||
        result.status == XECStatus::BackendUnavailable) {
        gLastError = result.diagnostic.empty()
            ? "XEC prepared-program backend failure"
            : result.diagnostic;
    } else {
        gLastError.clear();
    }
    return 1;
}

extern "C" int MosaicXECJITReleaseProgram(MosaicXECJITProgramHandle program) {
    std::shared_lock lifecycleLock(gLifecycleMutex);
    if (!active())
        return 0;
    std::unique_lock programLock(gProgramMutex);
    if (gPrograms.erase(program) == 0) {
        gLastError = "unknown XEC prepared-program handle";
        return 0;
    }
    gLastError.clear();
    return 1;
}

extern "C" void MosaicXECJITClearPrograms(void) {
    std::shared_lock lifecycleLock(gLifecycleMutex);
    if (!active())
        return;
    clearPreparedPrograms();
    gLastError.clear();
}

extern "C" const char* MosaicXECJITLastError(void) {
    return gLastError.c_str();
}
