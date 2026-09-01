/*
 * MosaicXEC — shared Metal XIR source fragments
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once

#include <string_view>

#define MOSAIC_METAL_XIR_SHARED_TYPES R"METAL(
#include <metal_stdlib>
using namespace metal;

struct XIRInstruction {
    uint opcode;
    uint destination;
    uint source0;
    uint source1;
    ulong immediate;
};

struct XECMachineState {
    ulong registers[32];
    ulong programCounter;
    ulong steps;
    uint predicate;
    uint status;
};

struct XECBatchDescriptor {
    uint submittedContextCount;
    uint stateCapacity;
    ulong memorySize;
};

)METAL"

#define MOSAIC_METAL_XIR_MEMORY_HELPERS R"METAL(
inline bool xec_valid_u64_range(ulong address, ulong memorySize) {
    return address <= memorySize && memorySize - address >= 8ul;
}

inline ulong xec_load_u64(device const uchar* memory, ulong address) {
    ulong value = 0ul;
    for (uint byteIndex = 0u; byteIndex < 8u; ++byteIndex)
        value |= ((ulong)memory[address + byteIndex]) << (byteIndex * 8u);
    return value;
}

inline void xec_store_u64(device uchar* memory, ulong address, ulong value) {
    for (uint byteIndex = 0u; byteIndex < 8u; ++byteIndex)
        memory[address + byteIndex] = (uchar)((value >> (byteIndex * 8u)) & 0xfful);
}

)METAL"

namespace mosaic::gpuexec::detail {
inline constexpr std::string_view kMetalXIRSharedTypes = MOSAIC_METAL_XIR_SHARED_TYPES;
inline constexpr std::string_view kMetalXIRMemoryHelpers = MOSAIC_METAL_XIR_MEMORY_HELPERS;
}  // namespace mosaic::gpuexec::detail
