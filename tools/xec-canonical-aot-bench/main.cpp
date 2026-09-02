/* MosaicXEC canonical pinned-AOT benchmark. SPDX-License-Identifier: AGPL-3.0-only */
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

#include <mosaic/exec/XECCanonicalAOTExecutor.h>
#include <mosaic/exec/XECCanonicalKernelPlan.h>
#include <mosaic/exec/XECExecutionPlanCache.h>
#include <mosaic/exec/XECReplicatedExecutor.h>

namespace {
using Clock = std::chrono::steady_clock;
using namespace mosaic::exec;

volatile uint64_t gSink = 0;
constexpr uint32_t kTimedExecutionsPerSample = 64;
constexpr uint64_t kHashOffset = 1469598103934665603ULL;
constexpr uint64_t kHashPrime = 1099511628211ULL;

struct Distribution { double min = 0, p50 = 0, p95 = 0, p99 = 0, max = 0; };
struct BenchmarkResult { Distribution timing; uint64_t checksum = 0; };
struct StrictState { uint64_t r0 = 0; uint64_t r1 = 0; };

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

[[nodiscard]] StrictState executeReferenceStrict(StrictState state) noexcept {
    for (uint32_t i = 0; i < 32; ++i) {
        const uint64_t r2 = state.r0 + state.r1;
        const uint64_t r3 = r2 ^ state.r1;
        const uint64_t r4 = r3 << (state.r1 & 63U);
        const uint64_t r5 = r4 | r2;
        const uint64_t r6 = r5 - state.r1;
        const uint64_t r7 = r6 & state.r0;
        state.r0 = r7 + r2;
        state.r1 ^= state.r0;
    }
    return state;
}

XIRInstruction op(XIROpcode code, uint32_t d, uint32_t a, uint32_t b) {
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

size_t parseCount(const char* text, size_t fallback) {
    if (!text || !*text) return fallback;
    char* end = nullptr;
    const auto value = std::strtoull(text, &end, 10);
    if (end == text || *end || value == 0 || value > std::numeric_limits<size_t>::max())
        return fallback;
    return static_cast<size_t>(value);
}

Distribution summarize(std::vector<uint64_t> values) {
    std::sort(values.begin(), values.end());
    const auto valueAt = [&](double percentile) {
        const double position = percentile * static_cast<double>(values.size() - 1);
        const size_t low = static_cast<size_t>(position);
        const size_t high = std::min(low + 1, values.size() - 1);
        const double fraction = position - static_cast<double>(low);
        return (static_cast<double>(values[low]) * (1.0 - fraction) +
                static_cast<double>(values[high]) * fraction) /
               static_cast<double>(kTimedExecutionsPerSample);
    };
    return {
        static_cast<double>(values.front()) / kTimedExecutionsPerSample,
        valueAt(.50), valueAt(.95), valueAt(.99),
        static_cast<double>(values.back()) / kTimedExecutionsPerSample,
    };
}

template <class Run>
BenchmarkResult benchmark(size_t warmups, size_t samples, Run&& run) {
    std::vector<uint64_t> values;
    values.reserve(samples);
    for (size_t i = 0; i < warmups; ++i)
        gSink = mixChecksum(gSink, run(i) ^ static_cast<uint64_t>(i));

    uint64_t checksum = kHashOffset;
    for (size_t i = 0; i < samples; ++i) {
        const auto begin = Clock::now();
        const uint64_t sampleChecksum = run(i + warmups);
        const auto end = Clock::now();
        checksum = mixChecksum(checksum, sampleChecksum ^ static_cast<uint64_t>(i));
        gSink = mixChecksum(gSink, sampleChecksum + static_cast<uint64_t>(i));
        values.push_back(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count()));
    }
    return {.timing = summarize(std::move(values)), .checksum = checksum};
}

[[nodiscard]] uint64_t referenceSampleChecksum(size_t sample) noexcept {
    uint64_t checksum = kHashOffset;
    for (uint32_t execution = 0; execution < kTimedExecutionsPerSample; ++execution) {
        const uint64_t seed = sample * kTimedExecutionsPerSample + execution;
        const StrictState state = executeReferenceStrict({3 + seed, 5 + seed * 17U});
        checksum = mixChecksum(checksum, stateChecksum(state.r0, state.r1, execution));
    }
    return checksum;
}

[[nodiscard]] uint64_t expectedMeasuredChecksum(size_t warmups, size_t samples) noexcept {
    uint64_t checksum = kHashOffset;
    for (size_t i = 0; i < samples; ++i)
        checksum = mixChecksum(
            checksum,
            referenceSampleChecksum(i + warmups) ^ static_cast<uint64_t>(i));
    return checksum;
}

void print(const char* name, const BenchmarkResult& result) {
    const Distribution& d = result.timing;
    const double throughput = d.p50 == 0.0 ? 0.0 : 256000.0 / d.p50;
    std::cout << std::left << std::setw(28) << name
              << std::right << std::setw(12) << std::fixed << std::setprecision(2) << d.min
              << std::setw(12) << d.p50 << std::setw(12) << d.p95
              << std::setw(12) << d.p99 << std::setw(12) << d.max
              << std::setw(18) << std::setprecision(1) << throughput << '\n';
}

}  // namespace

int main(int argc, char** argv) {
    const size_t samples = argc > 1 ? parseCount(argv[1], 5000) : 5000;
    const size_t warmups = argc > 2 ? parseCount(argv[2], 500) : 500;
    const auto source = makeStrictChain();
    constexpr uint32_t liveOut = (uint32_t{1} << 0) | (uint32_t{1} << 1);

    XECExecutionPlanCache plans;
    std::shared_ptr<const XECCompiledProgram> program;
    std::string diagnostic;
    bool hit = false;
    if (!plans.getOrCompile(source, program, hit, diagnostic,
            {.boundaryLiveRegisterMask = liveOut})) {
        std::cerr << diagnostic << '\n'; return 1;
    }
    if (!program || program->fastOperations.size() != 256 ||
        program->elidedInstructionCount != 0 || program->foldedInstructionCount != 0) {
        std::cerr << "canonical benchmark is not strict dynamic XIR\n"; return 2;
    }

    XECCanonicalKernelPlan canonical;
    XECCanonicalAOTPlan aot;
    if (!buildXECCanonicalKernelPlan(*program, canonical, diagnostic) ||
        !buildXECCanonicalAOTPlan(*program, canonical, aot, diagnostic)) {
        std::cerr << diagnostic << '\n'; return 3;
    }
    if (aot.enabledRegions != 1 || aot.coveredOperations != source.size() ||
        aot.regions[0].kind != XECCanonicalAOTKernelKind::Recurrence8) {
        std::cerr << "canonical AOT catalog did not fully cover strict chain\n"; return 4;
    }

    std::array<std::byte, 1> memory{};
    XECReplicatedCPUExecutor replicated;
    XECCanonicalAOTCPUExecutor canonicalExecutor;

    for (uint64_t seed : {0ULL, 1ULL, 0x123456789ULL, 0xfedcba987ULL}) {
        const StrictState reference = executeReferenceStrict({3 + seed, 5 + seed * 17U});

        XECMachineState replicatedState{};
        replicatedState.registers[0] = 3 + seed;
        replicatedState.registers[1] = 5 + seed * 17U;
        const auto replicatedResult = replicated.execute(
            *program, memory, replicatedState, source.size());

        XECMachineState canonicalState{};
        canonicalState.registers[0] = 3 + seed;
        canonicalState.registers[1] = 5 + seed * 17U;
        const auto canonicalResult = canonicalExecutor.execute(
            *program, canonical, aot, memory, canonicalState, source.size());

        if (replicatedResult.status != XECStatus::BudgetExhausted ||
            canonicalResult.status != XECStatus::BudgetExhausted ||
            replicatedState.registers[0] != reference.r0 ||
            replicatedState.registers[1] != reference.r1 ||
            canonicalState.registers[0] != reference.r0 ||
            canonicalState.registers[1] != reference.r1 ||
            canonicalState.programCounter != source.size() ||
            canonicalState.steps != source.size()) {
            std::cerr << "canonical AOT independent semantic cross-check failed\n";
            return 5;
        }
    }

    const auto replicatedTiming = benchmark(warmups, samples, [&](size_t sample) {
        uint64_t checksum = kHashOffset;
        for (uint32_t execution = 0; execution < kTimedExecutionsPerSample; ++execution) {
            const uint64_t seed = sample * kTimedExecutionsPerSample + execution;
            XECMachineState state{};
            state.registers[0] = 3 + seed;
            state.registers[1] = 5 + seed * 17U;
            const auto result = replicated.execute(*program, memory, state, source.size());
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
                *program, canonical, aot, memory, state, source.size());
            if (result.status != XECStatus::BudgetExhausted) std::abort();
            checksum = mixChecksum(
                checksum, stateChecksum(state.registers[0], state.registers[1], execution));
        }
        return checksum;
    });

    const uint64_t expectedChecksum = expectedMeasuredChecksum(warmups, samples);
    const bool checksumValid = replicatedTiming.checksum == expectedChecksum &&
                               canonicalTiming.checksum == expectedChecksum;
    if (!checksumValid) {
        std::cerr << "canonical AOT measured checksum validation failed\n";
        return 6;
    }

    std::cout << "MosaicXEC canonical AOT benchmark sourceXIR=256 fastOps=256"
              << " elided=0 folded=0 timedExecutionsPerSample="
              << kTimedExecutionsPerSample << " kernel=Recurrence8 repetitions="
              << aot.regions[0].repetitionCount << " coveredOps=" << aot.coveredOperations
              << " structuralHash=" << canonical.regions[0].structuralHash << '\n';
    std::cout << "validation semanticCrossCheck=true checksumValidation=true"
              << " backend=scalar-canonical-aot fallbackCount=0 valid=true\n";
    std::cout << std::left << std::setw(28) << "tier"
              << std::right << std::setw(12) << "min ns" << std::setw(12) << "p50 ns"
              << std::setw(12) << "p95 ns" << std::setw(12) << "p99 ns"
              << std::setw(12) << "max ns" << std::setw(18) << "M raw XIR/s" << '\n';
    print("replicated-8", replicatedTiming);
    print("canonical AOT pinned", canonicalTiming);
    std::cout << "replicatedChecksum=" << replicatedTiming.checksum
              << " canonicalChecksum=" << canonicalTiming.checksum
              << " expectedChecksum=" << expectedChecksum
              << " sink=" << gSink << '\n';
    return 0;
}
