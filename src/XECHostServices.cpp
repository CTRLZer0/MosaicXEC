/*
 * MosaicXEC — host service boundary
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECHostServices.h>

#include <atomic>

namespace mosaic::exec {
namespace {

std::atomic_flag gHostServicesLock = ATOMIC_FLAG_INIT;
XECHostServices gHostServices;

class HostServicesGuard final {
public:
    HostServicesGuard() noexcept {
        while (gHostServicesLock.test_and_set(std::memory_order_acquire)) {
            // Configuration/snapshot access is intentionally tiny and occurs on
            // control/session paths, never in the XIR instruction hot loop.
        }
    }

    ~HostServicesGuard() {
        gHostServicesLock.clear(std::memory_order_release);
    }

    HostServicesGuard(const HostServicesGuard&) = delete;
    HostServicesGuard& operator=(const HostServicesGuard&) = delete;
};

}  // namespace

void setXECHostServices(XECHostServices services) noexcept {
    const HostServicesGuard guard;
    gHostServices = services;
}

XECHostServices xecHostServices() noexcept {
    const HostServicesGuard guard;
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
