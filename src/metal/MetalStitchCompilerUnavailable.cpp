/* MosaicXEC — unavailable Metal stitch compiler. SPDX-License-Identifier: AGPL-3.0-only */
#include <mosaic/gpuexec/MetalStitchCompiler.h>
namespace mosaic::gpuexec {
std::unique_ptr<MetalStitchCompiler> createMetalStitchCompiler(size_t,std::string& diagnostic){diagnostic="Metal function stitching is unavailable on this platform";return nullptr;}
}
