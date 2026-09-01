/* MosaicXEC — Metal XEC V3 session factory. SPDX-License-Identifier: AGPL-3.0-only */
#include <mosaic/gpuexec/GPUExecutionEngine.h>
#if defined(__APPLE__)
namespace mosaic::gpuexec {
[[nodiscard]] std::unique_ptr<GPUExecutionSession> createGPUExecutionSessionV3(
    const SessionDescriptor& descriptor, std::string& diagnostic);
std::unique_ptr<GPUExecutionSession> createGPUExecutionSession(
    const SessionDescriptor& descriptor, std::string& diagnostic) {
    return createGPUExecutionSessionV3(descriptor, diagnostic);
}
}  // namespace mosaic::gpuexec
#endif
