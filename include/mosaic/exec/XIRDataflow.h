#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>
#include <mosaic/exec/XIR.h>
namespace mosaic::exec {
enum class XIRDataflowError : uint8_t { None = 0, InvalidXIR, UnsupportedSideEffect, EmptyPlan };
struct XIRDataflowWave { std::vector<uint32_t> instructionIndices; };
struct XIRDataflowPlan { std::vector<XIRDataflowWave> waves; std::vector<uint32_t> waveByInstruction; size_t instructionCount = 0; size_t maximumParallelWidth = 0; bool writesPredicate = false; [[nodiscard]] bool parallel() const noexcept { return maximumParallelWidth > 1; } [[nodiscard]] double averageParallelWidth() const noexcept { return waves.empty() ? 0.0 : static_cast<double>(instructionCount) / static_cast<double>(waves.size()); } };
struct XIRDataflowBuildResult { XIRDataflowError error = XIRDataflowError::None; XIRDataflowPlan plan; std::string diagnostic; [[nodiscard]] bool succeeded() const noexcept { return error == XIRDataflowError::None; } };
[[nodiscard]] XIRDataflowBuildResult buildRegisterDataflowPlan(std::span<const XIRInstruction> program);
}  // namespace mosaic::exec
