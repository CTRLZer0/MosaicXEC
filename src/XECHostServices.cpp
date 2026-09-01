/*
 * MosaicXEC — host service boundary
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECHostServices.h>

#include <mutex>

namespace mosaic::exec {
namespace {

std::mutex gHostServicesMutex;
XECHostServices gHostServices;

}  // namespace

void setXECHostServices(XECHostServices services) noexcept {
    const std::scoped_lock lock(gHostServicesMutex);
    gHostServices = services;
}

XECHostServices xecHostServices() noexcept {
    const std::scoped_lock lock(gHostServicesMutex);
    return gHostServices;
}

void* xecHostMetalDevice() noexcept {
    const XECHostServices services = xecHostServices();
    if (services.nativeMetalDevice == nullptr) return nullptr;
    return services.nativeMetalDevice(services.userContext);
}

void emitXECHostDiagnostic(XECHostDiagnosticLevel level,
                           std::string_view message) noexcept {
    const XECHostServices services = xecHostServices();
    if (services.diagnosticSink == nullptr) return;
    services.diagnosticSink(services.userContext, level, message);
}

}  // namespace mosaic::exec
