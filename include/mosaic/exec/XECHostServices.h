/*
 * MosaicXEC — host service boundary
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: process-wide integration hooks for resources owned by the embedding
 * application. The execution engine depends on this contract instead of host
 * subsystems such as Mosaic GraphicsBridge, making the backend reusable without
 * duplicating native devices or introducing reverse dependencies.
 */
#pragma once

#include <cstdint>
#include <string_view>

namespace mosaic::exec {

/// Lightweight diagnostic categories emitted at integration boundaries. Hot
/// execution telemetry remains owned by the adaptive profiler/cost model and is
/// intentionally not routed through this process-level hook.
enum class XECHostDiagnosticLevel : uint8_t {
    Debug = 0,
    Info,
    Warning,
    Error,
};

using XECNativeMetalDeviceProvider = void* (*)(void* userContext) noexcept;
using XECHostDiagnosticSink = void (*)(void* userContext,
                                       XECHostDiagnosticLevel level,
                                       std::string_view message) noexcept;

struct XECHostServices {
    void* userContext = nullptr;

    /// Returns an externally owned native `MTLDevice` as an opaque pointer. The
    /// provider retains ownership; MosaicXEC never releases the returned object.
    /// A null provider means the Apple backend may use its standalone default
    /// device policy instead.
    XECNativeMetalDeviceProvider nativeMetalDevice = nullptr;

    /// Optional low-frequency integration diagnostics. This is not a logging
    /// dependency and is never required for execution correctness.
    XECHostDiagnosticSink diagnosticSink = nullptr;
};

/// Atomically replaces the process integration services. Configuration is a
/// control-plane operation and may occur before or between runtime sessions;
/// execution code observes one complete snapshot at a time.
void setXECHostServices(XECHostServices services) noexcept;

/// Returns a coherent copy of the current process integration services.
[[nodiscard]] XECHostServices xecHostServices() noexcept;

/// Resolves the host-owned Metal device, if a provider is installed. This helper
/// deliberately does not create a fallback device: Apple backend code can decide
/// whether standalone fallback is appropriate for its own runtime mode.
[[nodiscard]] void* xecHostMetalDevice() noexcept;

void emitXECHostDiagnostic(XECHostDiagnosticLevel level,
                           std::string_view message) noexcept;

}  // namespace mosaic::exec
