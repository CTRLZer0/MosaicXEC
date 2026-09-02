/* MosaicXEC mixed emulator-trace benchmark. SPDX-License-Identifier: AGPL-3.0-only */
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

#include <mosaic/exec/XECCanonicalCoverage.h>
#include <mosaic/exec/XECExecutionEngine.h>
#include <mosaic/exec/XECReplicatedExecutor.h>

namespace {
using Clock = std::chrono::steady_clock;
using namespace mosaic::exec;

volatile uint64_t gSink = 0;
constexpr uint32_t kExecutionsPerSample = 64;
constexpr uint64_t kHashOffset = 1469598103934665603ULL;
constexpr uint64_t kHashPrime = 1099511628211ULL;

struct Distribution { double min = 0, p50 = 0, p95 = 0, p99 = 0, max = 0; };
struct BenchResult { Distribution timing; uint64_t checksum = 0; };

uint64_t mix(uint64_t hash, uint64_t value) noexcept {
    value ^= value >> 33U;
    value *= 0xff51afd7ed558ccdULL;
    value ^= value >> 33U;
    return (hash ^ value) * kHashPrime;
}

XIRInstruction op(XIROpcode code, uint32_t d = 0, uint32_t a = 0,
                  uint32_t b = 0, uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), d, a, b, imm};
}

void appendRecurrence(std::vector<XIRInstruction>& program, uint32_t repeats) {
    for (uint32_t i = 0; i < repeats; ++i) {
        program.push_back(op(XIROpcode::Add, 2, 0, 1));
        program.push_back(op(XIROpcode::BitXor, 3, 2, 1));
        program.push_back(op(XIROpcode::ShiftLeft, 4, 3, 1));
        program.push_back(op(XIROpcode::BitOr, 5, 4, 2));
        program.push_back(op(XIROpcode::Subtract, 6, 5, 1));
        program.push_back(op(XIROpcode::BitAnd, 7, 6, 0));
        program.push_back(op(XIROpcode::Add, 0, 7, 2));
        program.push_back(op(XIROpcode::BitXor, 1, 1, 0));
    }
}

std::vector<XIRInstruction> makeMixedTrace() {
    std::vector<XIRInstruction> program;
    program.reserve(256);
    for (uint32_t segment = 0; segment < 3; ++segment) {
        appendRecurrence(program, 8);  // 64 canonical operations.
        program.push_back(op(XIROpcode::Load64, 9, 8, 0, 0));
        program.push_back(op(XIROpcode::Add, 9, 9, 0));
        program.push_back(op(XIROpcode::Store64, 0, 8, 9, 0));
        program.push_back(op(XIROpcode::CompareEqual, 0, 9, 10));
        const uint64_t next = program.size() + 1U;
        program.push_back(op(XIROpcode::BranchIf, 0, 0, 0, next));
    }
    appendRecurrence(program, 6);      // 48 canonical operations.
    program.push_back(op(XIROpcode::Halt));
    return program;
}

size_t parseCount(const char* text, size_t fallback) {
    if (!text || !*text) return fallback;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (end == text || *end || value == 0 ||
        value > std::numeric_limits<size_t>::max()) return fallback;
    return static_cast<size_t>(value);
}

Distribution summarize(std::vector<uint64_t> values) {
    std::sort(values.begin(), values.end());
    const auto at = [&](double p) {
        const double position = p * static_cast<double>(values.size() - 1);
        const size_t low = static_cast<size_t>(position);
        const size_t high = std::min(low + 1, values.size() - 1);
        const double f = position - static_cast<double>(low);
        const double total = static_cast<double>(values[low]) * (1.0 - f) +
                             static_cast<double>(values[high]) * f;
        return total / kExecutionsPerSample;
    };
    return {
        static_cast<double>(values.front()) / kExecutionsPerSample,
        at(.50), at(.95), at(.99),
        static_cast<double>(values.back()) / kExecutionsPerSample,
    };
}

template <class Run>
BenchResult benchmark(size_t warmups, size_t samples, Run&& run) {
    std::vector<uint64_t> timings;
    timings.reserve(samples);
    for (size_t i = 0; i < warmups; ++i)
        gSink = mix(gSink, run(i));
    uint64_t checksum = kHashOffset;
    for (size_t i = 0; i < samples; ++i) {
        const auto start = Clock::now();
        const uint64_t sampleChecksum = run(i + warmups);
        const auto end = Clock::now();
        checksum = mix(checksum, sampleChecksum ^ i);
        gSink = mix(gSink, sampleChecksum + i);
        timings.push_back(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()));
    }
    return {summarize(std::move(timings)), checksum};
}

void initialize(XECMachineState& state, uint64_t seed) {
    state = {};
    state.registers[0] = 3 + seed;
    state.registers[1] = 5 + seed * 17U;
    state.registers[8] = 0;
    state.registers[10] = 0x8f4d3c2b1aULL ^ seed;
}

uint64_t checksumState(const XECMachineState& state,
                       const std::array<std::byte, 8>& memory) {
    uint64_t memoryValue = 0;
    for (uint32_t i = 0; i < 8; ++i)
        memoryValue |= static_cast<uint64_t>(std::to_integer<uint8_t>(memory[i])) << (i * 8U);
    uint64_t hash = mix(kHashOffset, state.registers[0]);
    hash = mix(hash, state.registers[1]);
    hash = mix(hash, state.registers[9]);
    return mix(hash, memoryValue);
}

void print(const char* name, const BenchResult& result, uint64_t xir) {
    const double throughput = result.timing.p50 == 0.0
        ? 0.0 : static_cast<double>(xir) * 1000.0 / result.timing.p50;
    std::cout << std::left << std::setw(24) << name << std::right
              << std::setw(12) << std::fixed << std::setprecision(2) << result.timing.min
              << std::setw(12) << result.timing.p50
              << std::setw(12) << result.timing.p95
              << std::setw(12) << result.timing.p99
              << std::setw(12) << result.timing.max
              << std::setw(18) << std::setprecision(1) << throughput << '\n';
}
}

int main(int argc, char** argv) {
    const size_t samples = argc > 1 ? parseCount(argv[1], 5000) : 5000;
    const size_t warmups = argc > 2 ? parseCount(argv[2], 500) : 500;
    const auto source = makeMixedTrace();
    if (source.size() != 256) {
        std::cerr << "mixed trace must remain exactly 256 XIR\n";
        return 1;
    }

    constexpr uint32_t liveOut =
        (uint32_t{1} << 0) | (uint32_t{1} << 1) | (uint32_t{1} << 8) |
        (uint32_t{1} << 9) | (uint32_t{1} << 10);
    XECExecutionEngine engine;
    XECPreparedProgram prepared;
    std::string diagnostic;
    if (!engine.prepare(
            source, prepared, diagnostic,
            {.boundaryLiveRegisterMask = liveOut,
             .enableCanonicalAOT = true,
             .enableDispatchlessWaves = true,
             .fallbackSliceInstructions = 32})) {
        std::cerr << diagnostic << '\n';
        return 2;
    }

    XECCanonicalCoverageReport coverage;
    if (!analyzeXECCanonicalCoverage(
            prepared.canonicalPlan(), prepared.canonicalAOTPlan(),
            coverage, diagnostic, 16)) {
        std::cerr << diagnostic << '\n';
        return 3;
    }

    XECReplicatedCPUExecutor replicated;
    // Semantic cross-check across multiple runtime inputs before timing.
    for (uint64_t seed : {0ULL, 1ULL, 0x123456789ULL, 0xfedcba987ULL}) {
        XECMachineState expected{};
        XECMachineState actual{};
        initialize(expected, seed);
        initialize(actual, seed);
        std::array<std::byte, 8> expectedMemory{};
        std::array<std::byte, 8> actualMemory{};
        const auto a = replicated.execute(
            *prepared.compiled(), expectedMemory, expected, source.size());
        XECPreparedExecutionTelemetry telemetry;
        const auto b = engine.execute(
            prepared, actualMemory, actual, source.size(), &telemetry);
        if (a.status != XECStatus::Halted || b.status != XECStatus::Halted ||
            checksumState(expected, expectedMemory) != checksumState(actual, actualMemory) ||
            telemetry.canonicalInstructions != 240 || telemetry.fallbackInstructions != 16 ||
            telemetry.tier != XECPreparedExecutionTier::Hybrid) {
            std::cerr << "mixed trace semantic/coverage validation failed\n";
            return 4;
        }
    }

    const auto replicatedTiming = benchmark(warmups, samples, [&](size_t sample) {
        uint64_t hash = kHashOffset;
        for (uint32_t execution = 0; execution < kExecutionsPerSample; ++execution) {
            const uint64_t seed = sample * kExecutionsPerSample + execution;
            XECMachineState state{};
            initialize(state, seed);
            std::array<std::byte, 8> memory{};
            const auto result = replicated.execute(
                *prepared.compiled(), memory, state, source.size());
            if (result.status != XECStatus::Halted) std::abort();
            hash = mix(hash, checksumState(state, memory) ^ execution);
        }
        return hash;
    });

    const auto hybridTiming = benchmark(warmups, samples, [&](size_t sample) {
        uint64_t hash = kHashOffset;
        for (uint32_t execution = 0; execution < kExecutionsPerSample; ++execution) {
            const uint64_t seed = sample * kExecutionsPerSample + execution;
            XECMachineState state{};
            initialize(state, seed);
            std::array<std::byte, 8> memory{};
            XECPreparedExecutionTelemetry telemetry;
            const auto result = engine.execute(
                prepared, memory, state, source.size(), &telemetry);
            if (result.status != XECStatus::Halted ||
                telemetry.canonicalInstructions != 240 ||
                telemetry.fallbackInstructions != 16) std::abort();
            hash = mix(hash, checksumState(state, memory) ^ execution);
        }
        return hash;
    });

    const bool checksumsValid = replicatedTiming.checksum == hybridTiming.checksum;
    const double sourceCoverage =
        100.0 * static_cast<double>(prepared.stats().canonicalCoveredOperations) /
        static_cast<double>(source.size());

    std::cout << "MosaicXEC mixed-emulator-trace sourceXIR=" << source.size()
              << " canonicalCovered=" << prepared.stats().canonicalCoveredOperations
              << " sourceCoveragePercent=" << std::fixed << std::setprecision(2)
              << sourceCoverage
              << " canonicalRegions=" << prepared.stats().canonicalEnabledRegions
              << " fallbackXIR=16 exec/sample=" << kExecutionsPerSample
              << " warmups=" << warmups << " samples=" << samples << '\n';
    std::cout << "canonicalPlanCoveragePercent=" << coverage.aotCoverage() * 100.0
              << " repeatedMotifCoveragePercent=" << coverage.repeatedMotifCoverage() * 100.0
              << " checksumValidation=" << (checksumsValid ? "true" : "false") << '\n';
    std::cout << std::left << std::setw(24) << "tier" << std::right
              << std::setw(12) << "min ns" << std::setw(12) << "p50 ns"
              << std::setw(12) << "p95 ns" << std::setw(12) << "p99 ns"
              << std::setw(12) << "max ns" << std::setw(18) << "M raw XIR/s" << '\n';
    print("replicated-8", replicatedTiming, source.size());
    print("hybrid prepared XEC", hybridTiming, source.size());
    std::cout << "replicatedChecksum=" << replicatedTiming.checksum
              << " hybridChecksum=" << hybridTiming.checksum
              << " valid=" << (checksumsValid ? "true" : "false") << '\n';
    return checksumsValid ? 0 : 5;
}
