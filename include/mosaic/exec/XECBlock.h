#pragma once
#include <cstddef>
#include <cstdint>
namespace mosaic::exec {
struct XECBlockKey { uint64_t guestAddress = 0; uint64_t generation = 0; [[nodiscard]] bool operator==(const XECBlockKey&) const noexcept = default; };
struct XECBlockKeyHash { [[nodiscard]] size_t operator()(const XECBlockKey& key) const noexcept { uint64_t mixed = key.guestAddress; mixed ^= key.generation + 0x9e3779b97f4a7c15ULL + (mixed << 6U) + (mixed >> 2U); mixed ^= mixed >> 33U; mixed *= 0xff51afd7ed558ccdULL; mixed ^= mixed >> 33U; return static_cast<size_t>(mixed); } };
}  // namespace mosaic::exec
