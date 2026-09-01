/* MosaicXEC — non-Apple Metal fallback. SPDX-License-Identifier: AGPL-3.0-only */
#include <mosaic/gpuexec/GPUExecutionEngine.h>
#if !defined(__APPLE__)
namespace mosaic::gpuexec {
Capabilities queryGPUExecutionCapabilities(){return{};}
std::unique_ptr<GPUExecutionSession> createGPUExecutionSession(const SessionDescriptor&,std::string& diagnostic){diagnostic="Metal compute is unavailable on this platform";return nullptr;}
}
#endif
