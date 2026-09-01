#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>
#include <mosaic/exec/XIR.h>
namespace mosaic::exec {
struct XIRLiveState { uint32_t registerMask = 0; bool predicate = false; };
struct XIRLivenessOptions { uint32_t liveOutRegisterMask = 0; bool predicateLiveOut = false; bool preservePreciseObservationState = true; };
struct XIRLivenessPlan { std::vector<XIRLiveState> liveAfter; uint32_t liveInRegisterMask = 0; bool predicateLiveIn = false; size_t deadPureInstructionCount = 0; };
enum class XIRLivenessError : uint8_t { None = 0, InvalidXIR, AllocationFailure };
struct XIRLivenessBuildResult { XIRLivenessError error = XIRLivenessError::None; XIRLivenessPlan plan; std::string diagnostic; [[nodiscard]] bool succeeded() const noexcept { return error == XIRLivenessError::None; } };
[[nodiscard]] XIRLivenessBuildResult buildXIRLivenessPlan(std::span<const XIRInstruction> program, XIRLivenessOptions options = {});
[[nodiscard]] bool xirInstructionIsDeadPureWrite(const XIRInstruction& instruction, XIRLiveState liveAfter) noexcept;
}  // namespace mosaic::exec
