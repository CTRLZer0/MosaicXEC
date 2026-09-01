#pragma once
#include <cstdint>
#include <span>
#include <mosaic/exec/XIR.h>
namespace mosaic::exec {
struct XIRRegisterUsage {
    uint32_t readMask = 0;
    uint32_t writeMask = 0;
    uint32_t liveInMask = 0;
    bool readsPredicate = false;
    bool writesPredicate = false;
    bool predicateLiveIn = false;
    [[nodiscard]] bool readsRegister(uint32_t index) const noexcept { return index < 32 && (readMask & (uint32_t{1} << index)) != 0; }
    [[nodiscard]] bool writesRegister(uint32_t index) const noexcept { return index < 32 && (writeMask & (uint32_t{1} << index)) != 0; }
    [[nodiscard]] bool needsRegisterInput(uint32_t index) const noexcept { return index < 32 && (liveInMask & (uint32_t{1} << index)) != 0; }
};
[[nodiscard]] XIRRegisterUsage analyzeXIRRegisterUsage(std::span<const XIRInstruction> program) noexcept;
}  // namespace mosaic::exec
