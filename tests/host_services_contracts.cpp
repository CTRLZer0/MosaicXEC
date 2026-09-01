#include <cassert>
#include <string_view>

#include <mosaic/exec/XECHostServices.h>

using namespace mosaic::exec;

namespace {

struct HostProbe {
    int deviceToken = 0;
    int diagnostics = 0;
    XECHostDiagnosticLevel lastLevel = XECHostDiagnosticLevel::Debug;
};

void* provideMetalDevice(void* context) noexcept {
    auto* probe = static_cast<HostProbe*>(context);
    return &probe->deviceToken;
}

void recordDiagnostic(void* context,
                      XECHostDiagnosticLevel level,
                      std::string_view message) noexcept {
    auto* probe = static_cast<HostProbe*>(context);
    ++probe->diagnostics;
    probe->lastLevel = level;
    assert(message == "host-boundary-contract");
}

}  // namespace

int main() {
    setXECHostServices({});
    assert(xecHostMetalDevice() == nullptr);

    HostProbe probe;
    XECHostServices services;
    services.userContext = &probe;
    services.nativeMetalDevice = &provideMetalDevice;
    services.diagnosticSink = &recordDiagnostic;
    setXECHostServices(services);

    const auto snapshot = xecHostServices();
    assert(snapshot.userContext == &probe);
    assert(snapshot.nativeMetalDevice == &provideMetalDevice);
    assert(snapshot.diagnosticSink == &recordDiagnostic);
    assert(xecHostMetalDevice() == &probe.deviceToken);

    emitXECHostDiagnostic(XECHostDiagnosticLevel::Warning,
                          "host-boundary-contract");
    assert(probe.diagnostics == 1);
    assert(probe.lastLevel == XECHostDiagnosticLevel::Warning);

    setXECHostServices({});
    assert(xecHostMetalDevice() == nullptr);
    return 0;
}
