#include <mosaic/exec/XIRMemoryFootprint.h>
#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <mosaic/exec/XIRAnalysis.h>
namespace mosaic::exec {
namespace {
using ConstantRegisterFile = std::array<std::optional<uint64_t>, 32>;
[[nodiscard]] bool checkedAddressRange(uint64_t base, uint64_t immediate, XIRMemoryRange& range) noexcept { if (base > std::numeric_limits<uint64_t>::max() - immediate) return false; const uint64_t address = base + immediate; constexpr uint64_t kWidth = sizeof(uint64_t); if (address > std::numeric_limits<uint64_t>::max() - kWidth) return false; range = {.begin = address, .end = address + kWidth}; return true; }
void failClosedForEffects(std::span<const XIRInstruction> program, XIRMemoryFootprint& footprint) noexcept { for (const auto& instruction : program) { switch (static_cast<XIROpcode>(instruction.opcode)) { case XIROpcode::Load64: footprint.unknownReads = true; break; case XIROpcode::Store64: footprint.unknownWrites = true; break; default: break; } } }
[[nodiscard]] bool mergeable(XIRMemoryRange lhs, XIRMemoryRange rhs) noexcept { return lhs.begin <= rhs.end && rhs.begin <= lhs.end; }
void normalizeRanges(std::vector<XIRMemoryRange>& ranges) { if (ranges.size() < 2) return; std::sort(ranges.begin(), ranges.end(), [](const auto& lhs, const auto& rhs) { return lhs.begin < rhs.begin || (lhs.begin == rhs.begin && lhs.end < rhs.end); }); size_t output = 0; for (size_t index = 1; index < ranges.size(); ++index) { auto& current = ranges[output]; const auto& next = ranges[index]; if (next.begin <= current.end) current.end = std::max(current.end, next.end); else { ++output; ranges[output] = next; } } ranges.resize(output + 1); }
void appendRange(std::vector<XIRMemoryRange>& ranges, XIRMemoryRange range, size_t maximum, bool& unknown) { if (unknown) return; if (maximum == 0) { ranges.clear(); unknown = true; return; } bool merged = false; for (auto& existing : ranges) { if (!mergeable(existing, range)) continue; existing.begin = std::min(existing.begin, range.begin); existing.end = std::max(existing.end, range.end); merged = true; break; } if (merged) { normalizeRanges(ranges); return; } if (ranges.size() >= maximum) { ranges.clear(); unknown = true; return; } ranges.push_back(range); }
[[nodiscard]] std::optional<uint64_t> binaryConstant(XIROpcode opcode, const std::optional<uint64_t>& lhs, const std::optional<uint64_t>& rhs) noexcept { if (!lhs.has_value() || !rhs.has_value()) return std::nullopt; switch (opcode) { case XIROpcode::Add: return *lhs + *rhs; case XIROpcode::Subtract: return *lhs - *rhs; case XIROpcode::BitAnd: return *lhs & *rhs; case XIROpcode::BitOr: return *lhs | *rhs; case XIROpcode::BitXor: return *lhs ^ *rhs; case XIROpcode::ShiftLeft: return *lhs << (*rhs & 63U); case XIROpcode::ShiftRight: return *lhs >> (*rhs & 63U); default: return std::nullopt; } }
[[nodiscard]] bool rangesOverlap(XIRMemoryRange lhs, XIRMemoryRange rhs) noexcept { return lhs.begin < rhs.end && rhs.begin < lhs.end; }
[[nodiscard]] bool anyOverlap(std::span<const XIRMemoryRange> lhs, std::span<const XIRMemoryRange> rhs) noexcept { size_t left = 0, right = 0; while (left < lhs.size() && right < rhs.size()) { if (rangesOverlap(lhs[left], rhs[right])) return true; if (lhs[left].end <= rhs[right].begin) ++left; else ++right; } return false; }
}
XIRMemoryFootprint analyzeXIRMemoryFootprint(std::span<const XIRInstruction> program, XIRMemoryFootprintLimits limits) {
    XIRMemoryFootprint footprint; if (program.empty() || program.size() > limits.maxInstructions || !validateXIR(program).valid()) { failClosedForEffects(program, footprint); return footprint; }
    for (const auto& instruction : program) if (static_cast<XIROpcode>(instruction.opcode) == XIROpcode::BranchIf) { footprint.controlFlow = true; failClosedForEffects(program, footprint); footprint.reads.clear(); footprint.writes.clear(); return footprint; }
    ConstantRegisterFile constants{}; bool terminated = false;
    for (const auto& instruction : program) { if (terminated) break; const auto opcode = static_cast<XIROpcode>(instruction.opcode); switch (opcode) {
        case XIROpcode::Nop: break; case XIROpcode::MoveImmediate: constants[instruction.destination] = instruction.immediate; break; case XIROpcode::Move: constants[instruction.destination] = constants[instruction.source0]; break;
        case XIROpcode::Add: case XIROpcode::Subtract: case XIROpcode::BitAnd: case XIROpcode::BitOr: case XIROpcode::BitXor: case XIROpcode::ShiftLeft: case XIROpcode::ShiftRight: constants[instruction.destination] = binaryConstant(opcode, constants[instruction.source0], constants[instruction.source1]); break;
        case XIROpcode::Load64: { const auto base = constants[instruction.source0]; if (!base.has_value()) footprint.unknownReads = true; else { XIRMemoryRange range; if (!checkedAddressRange(*base, instruction.immediate, range)) { footprint.addressOverflowTrap = true; terminated = true; break; } appendRange(footprint.reads, range, limits.maxRangesPerAccessKind, footprint.unknownReads); } constants[instruction.destination].reset(); break; }
        case XIROpcode::Store64: { const auto base = constants[instruction.source0]; if (!base.has_value()) footprint.unknownWrites = true; else { XIRMemoryRange range; if (!checkedAddressRange(*base, instruction.immediate, range)) { footprint.addressOverflowTrap = true; terminated = true; break; } appendRange(footprint.writes, range, limits.maxRangesPerAccessKind, footprint.unknownWrites); } break; }
        case XIROpcode::CompareEqual: break; case XIROpcode::BranchIf: break; case XIROpcode::Halt: terminated = true; break;
    } }
    normalizeRanges(footprint.reads); normalizeRanges(footprint.writes); return footprint;
}
bool xirMemoryFootprintsConflict(const XIRMemoryFootprint& lhs, const XIRMemoryFootprint& rhs) noexcept {
    if (!lhs.writesMemory() && !rhs.writesMemory()) return false;
    if (lhs.unknownWrites && (rhs.readsMemory() || rhs.writesMemory())) return true; if (rhs.unknownWrites && (lhs.readsMemory() || lhs.writesMemory())) return true; if (lhs.unknownReads && rhs.writesMemory()) return true; if (rhs.unknownReads && lhs.writesMemory()) return true;
    return anyOverlap(lhs.writes, rhs.reads) || anyOverlap(lhs.writes, rhs.writes) || anyOverlap(rhs.writes, lhs.reads);
}
}  // namespace mosaic::exec
