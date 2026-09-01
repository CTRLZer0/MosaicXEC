/* MosaicXEC native-AOT semantic ceiling benchmark. SPDX-License-Identifier: AGPL-3.0-only */
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <mosaic/exec/XECExecutionPlanCache.h>
#include <mosaic/exec/XECReplicatedExecutor.h>

namespace {
using Clock = std::chrono::steady_clock;
using namespace mosaic::exec;

#if defined(_MSC_VER)
#define XEC_NOINLINE __declspec(noinline)
#elif defined(__clang__) || defined(__GNUC__)
#define XEC_NOINLINE __attribute__((noinline))
#else
#define XEC_NOINLINE
#endif

volatile uint64_t gChecksum = 0;

struct Distribution {
    uint64_t minimum = 0;
    double p50 = 0;
    double p95 = 0;
    double p99 = 0;
    uint64_t maximum = 0;
};

struct NativeState {
    uint64_t r0 = 0;
    uint64_t r1 = 0;
};

XIRInstruction op(XIROpcode code, uint32_t d = 0, uint32_t a = 0,
                  uint32_t b = 0) {
    return {static_cast<uint32_t>(code), d, a, b, 0};
}

std::vector<XIRInstruction> makeStrictChain() {
    std::vector<XIRInstruction> program;
    program.reserve(256);
    for (uint32_t i = 0; i < 32; ++i) {
        program.push_back(op(XIROpcode::Add, 2, 0, 1));
        program.push_back(op(XIROpcode::BitXor, 3, 2, 1));
        program.push_back(op(XIROpcode::ShiftLeft, 4, 3, 1));
        program.push_back(op(XIROpcode::BitOr, 5, 4, 2));
        program.push_back(op(XIROpcode::Subtract, 6, 5, 1));
        program.push_back(op(XIROpcode::BitAnd, 7, 6, 0));
        program.push_back(op(XIROpcode::Add, 0, 7, 2));
        program.push_back(op(XIROpcode::BitXor, 1, 1, 0));
    }
    return program;
}

/// Direct semantic equivalent of the 256-XIR strict chain. The compiler sees a
/// normal AOT function with no XIR representation or virtual-register dispatch.
/// This is a native ceiling/reference, not a raw-XIR executor.
XEC_NOINLINE NativeState executeNativeStrict(NativeState state) noexcept {
    uint64_t r0 = state.r0;
    uint64_t r1 = state.r1;
    for (uint32_t i = 0; i < 32; ++i) {
        const uint64_t r2 = r0 + r1;
        const uint64_t r3 = r2 ^ r1;
        const uint64_t r4 = r3 << (r1 & 63U);
        const uint64_t r5 = r4 | r2;
        const uint64_t r6 = r5 - r1;
        const uint64_t r7 = r6 & r0;
        r0 = r7 + r2;
        r1 = r1 ^ r0;
    }
    return {.r0 = r0, .r1 = r1};
}

size_t parseCount(const char* text, size_t fallback) {
    if (!text || !*text) return fallback;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (end == text || *end || value == 0 ||
        value > std::numeric_limits<size_t>::max())
        return fallback;
    return static_cast<size_t>(value);
}

uint64_t elapsed(Clock::time_point start, Clock::time_point end) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
}

Distribution summarize(std::vector<uint64_t> values) {
    std::sort(values.begin(), values.end());
    const auto percentile = [&](double p) {
        const double position = p * static_cast<double>(values.size() - 1);
        const size_t low = static_cast<size_t>(position);
        const size_t high = std::min(low + 1, values.size() - 1);
        const double fraction = position - static_cast<double>(low);
        return static_cast<double>(values[low]) * (1.0 - fraction) +
               static_cast<double>(values[high]) * fraction;
    };
    return {
        .minimum = values.front(),
        .p50 = percentile(.50),
        .p95 = percentile(.95),
        .p99 = percentile(.99),
        .maximum = values.back(),
    };
}

template <typename Run>
Distribution benchmark(size_t warmups, size_t samples, Run&& run) {
    std::vector<uint64_t> timings;
    timings.reserve(samples);
    for (size_t i = 0; i < warmups; ++i)
        gChecksum = gChecksum ^ run(i);
    for (size_t i = 0; i < samples; ++i) {
        const auto start = Clock::now();
        const uint64_t checksum = run(i + warmups);
        const auto end = Clock::now();
        gChecksum = gChecksum ^ checksum;
        timings.push_back(elapsed(start, end));
    }
    return summarize(std::move(timings));
}

void print(const char* name, const Distribution& distribution,
           const char* classification) {
    constexpr double sourceXIR = 256.0;
    const double equivalent = distribution.p50 == 0.0
        ? 0.0 : sourceXIR * 1000.0 / distribution.p50;
    std::cout << std::left << std::setw(24) << name
              << std::setw(20) << classification
              << std::right << std::setw(10) << distribution.minimum
              << std::setw(12) << std::fixed << std::setprecision(1)
              << distribution.p50 << std::setw(12) << distribution.p95
              << std::setw(12) << distribution.p99
              << std::setw(10) << distribution.maximum
              << std::setw(20) << equivalent << '\n';
}

}  // namespace

int main(int argc, char** argv) {
    const size_t samples = argc > 1 ? parseCount(argv[1], 5000) : 5000;
    const size_t warmups = argc > 2 ? parseCount(argv[2], 500) : 500;
    const auto program = makeStrictChain();
    constexpr uint32_t liveOut = (uint32_t{1} << 0) | (uint32_t{1} << 1);

    XECExecutionPlanCache plans;
    std::shared_ptr<const XECCompiledProgram> compiled;
    std::string diagnostic;
    bool hit = false;
    if (!plans.getOrCompile(
            program, compiled, hit, diagnostic,
            {.boundaryLiveRegisterMask = liveOut})) {
        std::cerr << diagnostic << '\n';
        return 1;
    }
    if (!compiled || compiled->fastOperations.size() != program.size() ||
        compiled->elidedInstructionCount != 0 ||
        compiled->foldedInstructionCount != 0) {
        std::cerr << "native-reference workload no longer matches strict dynamic XIR\n";
        return 2;
    }

    std::array<std::byte, 1> memory{};
    XECReplicatedCPUExecutor replicated;

    const auto replicatedTiming = benchmark(warmups, samples, [&](size_t i) {
        XECMachineState state{};
        state.registers[0] = 3 + i;
        state.registers[1] = 5 + i * 17U;
        const auto result = replicated.execute(
            *compiled, memory, state, program.size());
        if (result.status != XECStatus::BudgetExhausted)
            std::abort();
        return state.registers[0] ^ state.registers[1];
    });

    const auto nativeTiming = benchmark(warmups, samples, [&](size_t i) {
        const NativeState result = executeNativeStrict({
            .r0 = 3 + i,
            .r1 = 5 + i * 17U,
        });
        return result.r0 ^ result.r1;
    });

    // One explicit semantic cross-check protects the native reference from
    // drifting away from the XIR workload when either side is edited later.
    XECMachineState expected{};
    expected.registers[0] = 0x123456789ULL;
    expected.registers[1] = 0xfedcba987ULL;
    const auto execution = replicated.execute(
        *compiled, memory, expected, program.size());
    const NativeState actual = executeNativeStrict({
        .r0 = 0x123456789ULL,
        .r1 = 0xfedcba987ULL,
    });
    if (execution.status != XECStatus::BudgetExhausted ||
        actual.r0 != expected.registers[0] ||
        actual.r1 != expected.registers[1]) {
        std::cerr << "native AOT reference semantic mismatch\n";
        return 3;
    }

    std::cout << "MosaicXEC native AOT ceiling benchmark"
              << " sourceXIR=256 fastOps=" << compiled->fastOperations.size()
              << " elided=" << compiled->elidedInstructionCount
              << " folded=" << compiled->foldedInstructionCount
              << " warmups=" << warmups << " samples=" << samples << '\n';
    std::cout << std::left << std::setw(24) << "tier"
              << std::setw(20) << "classification"
              << std::right << std::setw(10) << "min ns"
              << std::setw(12) << "p50 ns" << std::setw(12) << "p95 ns"
              << std::setw(12) << "p99 ns" << std::setw(10) << "max ns"
              << std::setw(20) << "M source-equiv/s" << '\n';
    print("replicated-8", replicatedTiming, "raw dynamic");
    print("native AOT", nativeTiming, "source-equivalent");
    std::cout << "checksum=" << gChecksum << '\n';
    return 0;
}
