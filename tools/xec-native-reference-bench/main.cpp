/* MosaicXEC native-AOT semantic ceiling benchmark. SPDX-License-Identifier: AGPL-3.0-only */
#include <algorithm>
#include <array>
#include <atomic>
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

#include <mosaic/exec/XECCanonicalAOTExecutor.h>
#include <mosaic/exec/XECCanonicalKernelPlan.h>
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

volatile uint64_t gSink = 0;
constexpr uint32_t kTimedExecutionsPerSample = 64;
constexpr uint64_t kHashOffset = 1469598103934665603ULL;
constexpr uint64_t kHashPrime = 1099511628211ULL;

struct Distribution {
    double minimum = 0;
    double p50 = 0;
    double p95 = 0;
    double p99 = 0;
    double maximum = 0;
};
struct BenchmarkResult { Distribution timing; uint64_t checksum = 0; };
struct NativeState { uint64_t r0 = 0; uint64_t r1 = 0; };

[[nodiscard]] uint64_t mixChecksum(uint64_t hash, uint64_t value) noexcept {
    value ^= value >> 33U;
    value *= 0xff51afd7ed558ccdULL;
    value ^= value >> 33U;
    return (hash ^ value) * kHashPrime;
}

[[nodiscard]] uint64_t stateChecksum(uint64_t r0, uint64_t r1, uint64_t tag) noexcept {
    uint64_t hash = mixChecksum(kHashOffset, r0);
    hash = mixChecksum(hash, r1);
    return mixChecksum(hash, tag);
}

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

inline void semanticBarrier(uint64_t& r0, uint64_t& r1) noexcept {
#if defined(__clang__) || defined(__GNUC__)
    __asm__ __volatile__("" : "+r"(r0), "+r"(r1) : : "memory");
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
    (void)r0;
    (void)r1;
#endif
}

/// Guarded native semantic reference for exactly one 256-XIR recurrence.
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
        r1 ^= r0;
        semanticBarrier(r0, r1);
    }
    return {.r0 = r0, .r1 = r1};
}

size_t parseCount(const char* text, size_t fallback) {
    if (!text || !*text) return fallback;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (end == text || *end || value == 0 ||
        value > std::numeric_limits<size_t>::max()) return fallback;
    return static_cast<size_t>(value);
}

uint64_t elapsed(Clock::time_point start, Clock::time_point end) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
}

Distribution summarizeNormalized(std::vector<uint64_t> values) {
    std::sort(values.begin(), values.end());
    const auto percentile = [&](double p) {
        const double position = p * static_cast<double>(values.size() - 1);
        const size_t low = static_cast<size_t>(position);
        const size_t high = std::min(low + 1, values.size() - 1);
        const double fraction = position - static_cast<double>(low);
        const double total = static_cast<double>(values[low]) * (1.0 - fraction) +
                             static_cast<double>(values[high]) * fraction;
        return total / static_cast<double>(kTimedExecutionsPerSample);
    };
    return {
        .minimum = static_cast<double>(values.front()) / kTimedExecutionsPerSample,
        .p50 = percentile(.50), .p95 = percentile(.95), .p99 = percentile(.99),
        .maximum = static_cast<double>(values.back()) / kTimedExecutionsPerSample,
    };
}

template <typename Run>
BenchmarkResult benchmark(size_t warmups, size_t samples, Run&& run) {
    std::vector<uint64_t> timings;
    timings.reserve(samples);
    for (size_t i = 0; i < warmups; ++i)
        gSink = mixChecksum(gSink, run(i) ^ static_cast<uint64_t>(i));

    uint64_t checksum = kHashOffset;
    for (size_t i = 0; i < samples; ++i) {
        const auto start = Clock::now();
        const uint64_t sampleChecksum = run(i + warmups);
        const auto end = Clock::now();
        checksum = mixChecksum(checksum, sampleChecksum ^ static_cast<uint64_t>(i));
        gSink = mixChecksum(gSink, sampleChecksum + static_cast<uint64_t>(i));
        timings.push_back(elapsed(start, end));
    }
    return {.timing = summarizeNormalized(std::move(timings)), .checksum = checksum};
}

void print(const char* name, const BenchmarkResult& result,
           const char* classification) {
    constexpr double sourceXIR = 256.0;
    const Distribution& distribution = result.timing;
    const double equivalent = distribution.p50 == 0.0
        ? 0.0 : sourceXIR * 1000.0 / distribution.p50;
    std::cout << std::left << std::setw(26) << name << std::setw(24) << classification
              << std::right << std::setw(12) << std::fixed << std::setprecision(2)
              << distribution.minimum << std::setw(12) << distribution.p50
              << std::setw(12) << distribution.p95 << std::setw(12) << distribution.p99
              << std::setw(12) << distribution.maximum << std::setw(20)
              << std::setprecision(1) << equivalent << '\n';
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
    if (!plans.getOrCompile(program, compiled, hit, diagnostic,
            {.boundaryLiveRegisterMask = liveOut})) {
        std::cerr << diagnostic << '\n'; return 1;
    }
    if (!compiled || compiled->fastOperations.size() != program.size() ||
        compiled->elidedInstructionCount != 0 || compiled->foldedInstructionCount != 0) {
        std::cerr << "native-reference workload no longer matches strict dynamic XIR\n";
        return 2;
    }

    XECCanonicalKernelPlan canonical;
    XECCanonicalAOTPlan aot;
    if (!buildXECCanonicalKernelPlan(*compiled, canonical, diagnostic) ||
        !buildXECCanonicalAOTPlan(*compiled, canonical, aot, diagnostic) ||
        aot.enabledRegions != 1 || aot.coveredOperations != program.size() ||
        aot.regions[0].kind != XECCanonicalAOTKernelKind::Recurrence8) {
        std::cerr << "native-reference suite requires full canonical Recurrence8 coverage\n";
        return 3;
    }

    std::array<std::byte, 1> memory{};
    XECReplicatedCPUExecutor replicated;
    XECCanonicalAOTCPUExecutor canonicalExecutor;

    for (uint64_t seed : {0ULL, 1ULL, 0x123456789ULL, 0xfedcba987ULL}) {
        const NativeState reference = executeNativeStrict({3 + seed, 5 + seed * 17U});

        XECMachineState replicatedState{};
        replicatedState.registers[0] = 3 + seed;
        replicatedState.registers[1] = 5 + seed * 17U;
        const auto replicatedResult = replicated.execute(
            *compiled, memory, replicatedState, program.size());

        XECMachineState canonicalState{};
        canonicalState.registers[0] = 3 + seed;
        canonicalState.registers[1] = 5 + seed * 17U;
        const auto canonicalResult = canonicalExecutor.execute(
            *compiled, canonical, aot, memory, canonicalState, program.size());

        if (replicatedResult.status != XECStatus::BudgetExhausted ||
            canonicalResult.status != XECStatus::BudgetExhausted ||
            replicatedState.registers[0] != reference.r0 ||
            replicatedState.registers[1] != reference.r1 ||
            canonicalState.registers[0] != reference.r0 ||
            canonicalState.registers[1] != reference.r1) {
            std::cerr << "replicated/canonical/native semantic cross-check failed\n";
            return 4;
        }
    }

    const auto replicatedTiming = benchmark(warmups, samples, [&](size_t sample) {
        uint64_t checksum = kHashOffset;
        for (uint32_t execution = 0; execution < kTimedExecutionsPerSample; ++execution) {
            const uint64_t seed = sample * kTimedExecutionsPerSample + execution;
            XECMachineState state{};
            state.registers[0] = 3 + seed;
            state.registers[1] = 5 + seed * 17U;
            const auto result = replicated.execute(*compiled, memory, state, program.size());
            if (result.status != XECStatus::BudgetExhausted) std::abort();
            checksum = mixChecksum(
                checksum, stateChecksum(state.registers[0], state.registers[1], execution));
        }
        return checksum;
    });

    const auto canonicalTiming = benchmark(warmups, samples, [&](size_t sample) {
        uint64_t checksum = kHashOffset;
        for (uint32_t execution = 0; execution < kTimedExecutionsPerSample; ++execution) {
            const uint64_t seed = sample * kTimedExecutionsPerSample + execution;
            XECMachineState state{};
            state.registers[0] = 3 + seed;
            state.registers[1] = 5 + seed * 17U;
            const auto result = canonicalExecutor.execute(
                *compiled, canonical, aot, memory, state, program.size());
            if (result.status != XECStatus::BudgetExhausted) std::abort();
            checksum = mixChecksum(
                checksum, stateChecksum(state.registers[0], state.registers[1], execution));
        }
        return checksum;
    });

    const auto nativeTiming = benchmark(warmups, samples, [&](size_t sample) {
        uint64_t checksum = kHashOffset;
        for (uint32_t execution = 0; execution < kTimedExecutionsPerSample; ++execution) {
            const uint64_t seed = sample * kTimedExecutionsPerSample + execution;
            const NativeState result = executeNativeStrict({3 + seed, 5 + seed * 17U});
            checksum = mixChecksum(checksum, stateChecksum(result.r0, result.r1, execution));
        }
        return checksum;
    });

    const bool checksumValid = replicatedTiming.checksum == nativeTiming.checksum &&
                               canonicalTiming.checksum == nativeTiming.checksum;
    if (!checksumValid) {
        std::cerr << "native-reference measured checksum validation failed\n";
        return 5;
    }

    const double canonicalLatencyOverNative =
        canonicalTiming.timing.p50 / nativeTiming.timing.p50;
    const double canonicalThroughputFractionOfNative =
        nativeTiming.timing.p50 / canonicalTiming.timing.p50;

    std::cout << "MosaicXEC guarded native AOT ceiling benchmark"
              << " sourceXIR=256 fastOps=" << compiled->fastOperations.size()
              << " elided=" << compiled->elidedInstructionCount
              << " folded=" << compiled->foldedInstructionCount
              << " timedExecutionsPerSample=" << kTimedExecutionsPerSample
              << " canonicalKernel=Recurrence8 coveredOps=" << aot.coveredOperations
              << " warmups=" << warmups << " samples=" << samples << '\n';
    std::cout << "validation semanticCrossCheck=true checksumValidation=true"
              << " canonicalFallbackCount=0 valid=true\n";
    std::cout << std::left << std::setw(26) << "tier" << std::setw(24) << "classification"
              << std::right << std::setw(12) << "min ns" << std::setw(12) << "p50 ns"
              << std::setw(12) << "p95 ns" << std::setw(12) << "p99 ns"
              << std::setw(12) << "max ns" << std::setw(20) << "M source-equiv/s" << '\n';
    print("replicated-8", replicatedTiming, "raw dynamic");
    print("canonical AOT pinned", canonicalTiming, "raw dynamic");
    print("native AOT guarded", nativeTiming, "source-equivalent");
    std::cout << std::fixed << std::setprecision(4)
              << "canonicalLatencyOverNative=" << canonicalLatencyOverNative
              << " canonicalThroughputFractionOfNative="
              << canonicalThroughputFractionOfNative << '\n';
    std::cout << "replicatedChecksum=" << replicatedTiming.checksum
              << " canonicalChecksum=" << canonicalTiming.checksum
              << " nativeChecksum=" << nativeTiming.checksum
              << " sink=" << gSink << '\n';
    return 0;
}
