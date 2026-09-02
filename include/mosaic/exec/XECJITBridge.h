/*
 * MosaicXEC — JIT compatibility C bridge
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: migration surface for runtimes that previously owned a writable-code
 * JIT cache. Guest executable-region metadata stays logical, while translated
 * XIR can be published into an opaque prepared-program handle and executed
 * through XEC without exposing host executable pointers.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    MOSAIC_XEC_GUEST_PROT_NONE = 0,
    MOSAIC_XEC_GUEST_PROT_READ = 1U << 0U,
    MOSAIC_XEC_GUEST_PROT_WRITE = 1U << 1U,
    MOSAIC_XEC_GUEST_PROT_EXEC = 1U << 2U,
};

enum {
    MOSAIC_XIR_NOP = 0,
    MOSAIC_XIR_MOVE_IMMEDIATE = 1,
    MOSAIC_XIR_MOVE = 2,
    MOSAIC_XIR_ADD = 3,
    MOSAIC_XIR_SUBTRACT = 4,
    MOSAIC_XIR_BIT_AND = 5,
    MOSAIC_XIR_BIT_OR = 6,
    MOSAIC_XIR_BIT_XOR = 7,
    MOSAIC_XIR_SHIFT_LEFT = 8,
    MOSAIC_XIR_SHIFT_RIGHT = 9,
    MOSAIC_XIR_LOAD64 = 10,
    MOSAIC_XIR_STORE64 = 11,
    MOSAIC_XIR_COMPARE_EQUAL = 12,
    MOSAIC_XIR_BRANCH_IF = 13,
    MOSAIC_XIR_HALT = 14,
};

enum {
    MOSAIC_XEC_STATUS_RUNNING = 0,
    MOSAIC_XEC_STATUS_HALTED = 1,
    MOSAIC_XEC_STATUS_BUDGET_EXHAUSTED = 2,
    MOSAIC_XEC_STATUS_INVALID_OPCODE = 3,
    MOSAIC_XEC_STATUS_INVALID_REGISTER = 4,
    MOSAIC_XEC_STATUS_INVALID_MEMORY_ACCESS = 5,
    MOSAIC_XEC_STATUS_INVALID_BRANCH_TARGET = 6,
    MOSAIC_XEC_STATUS_BACKEND_UNAVAILABLE = 7,
    MOSAIC_XEC_STATUS_BACKEND_FAILURE = 8,
};

enum {
    MOSAIC_XEC_EXEC_TIER_REPLICATED = 0,
    MOSAIC_XEC_EXEC_TIER_DISPATCHLESS_WAVE = 1,
    MOSAIC_XEC_EXEC_TIER_CANONICAL_AOT = 2,
    MOSAIC_XEC_EXEC_TIER_HYBRID = 3,
};

typedef struct MosaicXECJITMutation {
    uintptr_t base;
    size_t length;
    uint64_t previous_generation;
    uint64_t generation;
} MosaicXECJITMutation;

typedef struct MosaicXECJITRegion {
    uintptr_t base;
    size_t length;
    uint8_t guest_protection;
    uint64_t generation;
} MosaicXECJITRegion;

/// Stable C mirror of one XIR instruction. This remains ordinary data.
typedef struct MosaicXECXIRInstruction {
    uint32_t opcode;
    uint32_t destination;
    uint32_t source0;
    uint32_t source1;
    uint64_t immediate;
} MosaicXECXIRInstruction;

/// Stable C mirror of XECMachineState for low-friction emulator integration.
typedef struct MosaicXECMachineState {
    uint64_t registers[32];
    uint64_t program_counter;
    uint64_t steps;
    uint32_t predicate;
    uint32_t status;
} MosaicXECMachineState;

typedef uint64_t MosaicXECJITProgramHandle;

typedef struct MosaicXECPreparedProgramStats {
    uint64_t source_instructions;
    uint64_t optimized_fast_operations;
    uint64_t canonical_covered_operations;
    uint64_t wave_grouped_operations;
    uint64_t elided_instructions;
    uint64_t folded_instructions;
    uint32_t canonical_enabled_regions;
    uint32_t maximum_parallel_width;
    uint8_t execution_plan_cache_hit;
} MosaicXECPreparedProgramStats;

typedef struct MosaicXECExecutionTelemetry {
    uint8_t tier;
    uint64_t canonical_instructions;
    uint64_t fallback_instructions;
    uint32_t canonical_entries;
    uint32_t fallback_segments;
} MosaicXECExecutionTelemetry;

int MosaicXECJITActivate(void);
void MosaicXECJITDeactivate(void);
int MosaicXECJITIsActive(void);

int MosaicXECJITRegister(void* base, size_t length, uint8_t guest_protection,
                         MosaicXECJITMutation* mutation);
int MosaicXECJITProtect(void* base, size_t length, uint8_t guest_protection,
                        MosaicXECJITMutation* mutation);
int MosaicXECJITMarkDirty(void* base, size_t length,
                          MosaicXECJITMutation* mutation);
int MosaicXECJITUnregister(void* base, size_t length);
int MosaicXECJITLookup(const void* address, MosaicXECJITRegion* region);
uint8_t MosaicXECJITHostProtection(uint8_t guest_protection);

/// JIT-style publish/call migration API. Publish performs validation and all
/// reusable planning once; the returned handle contains no host code address.
int MosaicXECJITPublishXIR(const MosaicXECXIRInstruction* instructions,
                           size_t instruction_count,
                           uint32_t boundary_live_register_mask,
                           MosaicXECJITProgramHandle* program,
                           MosaicXECPreparedProgramStats* stats);

/// Optionally binds a prepared program to the logical executable region that
/// owns its guest code. Dirty/protection/release mutations automatically
/// invalidate bound handles, matching ordinary JIT code-cache expectations.
int MosaicXECJITBindProgram(MosaicXECJITProgramHandle program,
                            const void* guest_address);

int MosaicXECJITExecuteProgram(MosaicXECJITProgramHandle program,
                               void* memory,
                               size_t memory_size,
                               MosaicXECMachineState* state,
                               uint64_t instruction_budget,
                               MosaicXECExecutionTelemetry* telemetry);

int MosaicXECJITReleaseProgram(MosaicXECJITProgramHandle program);
void MosaicXECJITClearPrograms(void);

const char* MosaicXECJITLastError(void);

#ifdef __cplusplus
}
#endif
