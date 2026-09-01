#pragma once
#include <cstdint>
namespace mosaic::exec {
enum class XECBackendVariant : uint8_t { CPU = 0, MetalHot, MetalDataflow, MetalStitched };
enum class XECSubmissionBackend : uint8_t { CPU = 0, ClassicMetal, Metal4 };
[[nodiscard]] constexpr bool xecIsMetalVariant(XECBackendVariant variant) noexcept { return variant != XECBackendVariant::CPU; }
[[nodiscard]] constexpr bool xecIsMetalSubmissionBackend(XECSubmissionBackend backend) noexcept { return backend == XECSubmissionBackend::ClassicMetal || backend == XECSubmissionBackend::Metal4; }
}  // namespace mosaic::exec
