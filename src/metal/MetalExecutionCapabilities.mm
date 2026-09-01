/*
 * MosaicXEC — Metal execution capabilities
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <mosaic/exec/XECHostServices.h>
#include <mosaic/gpuexec/GPUExecutionEngine.h>

#ifndef MOSAIC_HAS_METAL4_XEC
#define MOSAIC_HAS_METAL4_XEC 0
#endif

namespace mosaic::gpuexec {
namespace {
[[nodiscard]] std::string metalDeviceName(id<MTLDevice> device) {
    if (device == nil || device.name == nil) return {};
    const char* name = device.name.UTF8String;
    return name == nullptr ? std::string{} : std::string(name);
}
[[nodiscard]] id<MTLDevice> resolveDevice() {
    if (void* hostDevice = exec::xecHostMetalDevice(); hostDevice != nullptr)
        return (__bridge id<MTLDevice>)hostDevice;
    return MTLCreateSystemDefaultDevice();
}
}

Capabilities queryGPUExecutionCapabilities() {
    Capabilities result;
    id<MTLDevice> device = resolveDevice();
    if (device == nil) return result;
    result.available = true;
    result.runtimeMetalCompilation = true;
    result.asynchronousCompilation = true;
    result.sharedStorage = true;
    // Shared storage is an API property; unifiedMemory captures the physical
    // CPU/GPU memory topology that matters to zero-copy execution economics.
    if (@available(macOS 10.15, iOS 13.0, tvOS 13.0, *))
        result.unifiedMemory = device.hasUnifiedMemory;
    result.hotBlockCompilation = true;
    result.deviceName = metalDeviceName(device);
    if (@available(macOS 10.14, iOS 12.0, tvOS 12.0, *)) {
        result.sharedEvents = true;
        result.batchedDispatch = true;
        result.registerDataflow = true;
        result.indirectCompute = true;
    }
    if (@available(macOS 12.0, iOS 15.0, tvOS 15.0, *))
        result.dynamicFunctions = true;
    result.submission.classicMetal = true;
    result.submission.classicXECSubmission = true;
    if (@available(macOS 13.0, iOS 16.0, *))
        result.submission.metal3Family = [device supportsFamily:MTLGPUFamilyMetal3];
#if MOSAIC_HAS_METAL4_XEC
    result.submission.metal4API = true;
    if (@available(macOS 26.0, iOS 26.0, *)) {
        result.submission.metal4Family = [device supportsFamily:MTLGPUFamilyMetal4];
        if (result.submission.metal4Family) {
            result.submission.groupedCommit = true;
            result.submission.reusableCommandBuffers = true;
            result.submission.reusableCommandAllocators = true;
        }
    }
#endif
    return result;
}
}  // namespace mosaic::gpuexec
