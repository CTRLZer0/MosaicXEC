/* MosaicXEC — unavailable Metal 4 runtime. SPDX-License-Identifier: AGPL-3.0-only */
#include <mosaic/gpuexec/Metal4SubmissionRuntime.h>
namespace mosaic::gpuexec {
std::unique_ptr<Metal4SubmissionRuntime> createMetal4SubmissionRuntime(size_t,std::string& diagnostic){diagnostic="Metal 4 XEC submission runtime is unavailable in this build";return nullptr;}
}
