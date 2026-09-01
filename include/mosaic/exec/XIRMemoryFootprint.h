#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#include <mosaic/exec/XIR.h>
namespace mosaic::exec {
struct XIRMemoryRange { uint64_t begin = 0; uint64_t end = 0; [[nodiscard]] bool valid() const noexcept { return begin < end; } };
struct XIRMemoryFootprint { std::vector<XIRMemoryRange> reads; std::vector<XIRMemoryRange> writes; bool unknownReads = false; bool unknownWrites = false; bool controlFlow = false; bool addressOverflowTrap = false; [[nodiscard]] bool readsMemory() const noexcept { return unknownReads || !reads.empty(); } [[nodiscard]] bool writesMemory() const noexcept { return unknownWrites || !writes.empty(); } [[nodiscard]] bool fullyKnown() const noexcept { return !unknownReads && !unknownWrites && !controlFlow; } };
struct XIRMemoryFootprintLimits { size_t maxInstructions = 4096; size_t maxRangesPerAccessKind = 64; };
[[nodiscard]] XIRMemoryFootprint analyzeXIRMemoryFootprint(std::span<const XIRInstruction> program, XIRMemoryFootprintLimits limits = {});
[[nodiscard]] bool xirMemoryFootprintsConflict(const XIRMemoryFootprint& lhs, const XIRMemoryFootprint& rhs) noexcept;
}  // namespace mosaic::exec
