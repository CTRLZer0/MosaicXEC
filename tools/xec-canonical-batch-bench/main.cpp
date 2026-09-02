/* MosaicXEC canonical multi-vector batch benchmark. SPDX-License-Identifier: AGPL-3.0-only */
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
#include <mosaic/exec/XECVectorBackend.h>
#include <mosaic/exec/XECVectorBatchState.h>

namespace {
using Clock = std::chrono::steady_clock;
using namespace mosaic::exec;

constexpr uint32_t kSourceXIR = 256;
constexpr uint32_t kExecutionsPerSample = 64;
constexpr uint64_t kHashOffset = 1469598103934665603ULL;
constexpr uint64_t kHashPrime = 1099511628211ULL;
volatile uint64_t gSink = 0;

struct Distribution { double min = 0, p50 = 0, p95 = 0, p99 = 0, max = 0; };
struct BenchResult { Distribution timing; uint64_t checksum = 0; };
struct Values { uint64_t r0 = 0; uint64_t r1 = 0; };

uint64_t mix(uint64_t hash, uint64_t value) noexcept {
    value ^= value >> 33U;
    value *= 0xff51afd7ed558ccdULL;
    value ^= value >> 33U;
    return (hash ^ value) * kHashPrime;
}

Values initialValues(uint64_t seed, uint32_t lane) noexcept {
    const uint64_t laneSalt = 0x9e3779b97f4a7c15ULL * (lane + 1U);
    return {3U + seed + laneSalt, 5U + seed * 17U + (laneSalt >> 7U)};
}

Values reference(Values state) noexcept {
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

std::vector<XIRInstruction> makeProgram() {
    std::vector<XIRInstruction> program;
    program.reserve(kSourceXIR);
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
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (end == text || *end || value == 0 || value > std::numeric_limits<size_t>::max())
        return fallback;
    return static_cast<size_t>(value);
}

Distribution summarize(std::vector<uint64_t> values) {
    std::sort(values.begin(), values.end());
    const auto at = [&](double p) {
        const double position = p * static_cast<double>(values.size() - 1);
        const size_t low = static_cast<size_t>(position);
        const size_t high = std::min(low + 1, values.size() - 1);
        const double fraction = position - static_cast<double>(low);
        const double total = static_cast<double>(values[low]) * (1.0 - fraction) +
                             static_cast<double>(values[high]) * fraction;
        return total / kExecutionsPerSample;
    };
    return {
        static_cast<double>(values.front()) / kExecutionsPerSample,
        at(.50), at(.95), at(.99),
        static_cast<double>(values.back()) / kExecutionsPerSample,
    };
}

template <class Prepare, class Run, class Checksum>
BenchResult benchmarkPrepared(size_t warmups, size_t samples,
                              Prepare&& prepare, Run&& run, Checksum&& checksum) {
    std::vector<uint64_t> timings;
    timings.reserve(samples);
    for (size_t i = 0; i < warmups; ++i) {
        prepare(i);
        run();
        gSink = mix(gSink, checksum());
    }
    uint64_t measured = kHashOffset;
    for (size_t i = 0; i < samples; ++i) {
        prepare(i + warmups);
        const auto start = Clock::now();
        run();
        const auto end = Clock::now();
        const uint64_t sample = checksum();
        measured = mix(measured, sample ^ i);
        gSink = mix(gSink, sample + i);
        timings.push_back(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()));
    }
    return {summarize(std::move(timings)), measured};
}

uint64_t expectedChecksum(size_t warmups, size_t samples, uint32_t contexts) noexcept {
    uint64_t outer = kHashOffset;
    for (size_t sampleIndex = 0; sampleIndex < samples; ++sampleIndex) {
        const uint64_t sample = sampleIndex + warmups;
        uint64_t hash = kHashOffset;
        for (uint32_t execution = 0; execution < kExecutionsPerSample; ++execution) {
            const uint64_t seed = sample * kExecutionsPerSample + execution;
            for (uint32_t lane = 0; lane < contexts; ++lane) {
                const Values out = reference(initialValues(seed, lane));
                hash = mix(hash, out.r0);
                hash = mix(hash, out.r1);
            }
        }
        outer = mix(outer, hash ^ sampleIndex);
    }
    return outer;
}

void initializeScalar(XECMachineState& state, uint64_t seed) noexcept {
    state = {};
    const Values values = initialValues(seed, 0);
    state.registers[0] = values.r0;
    state.registers[1] = values.r1;
}

void initializeBatch(XECVectorBatchState& state, uint64_t seed, uint32_t contexts) noexcept {
    state = {};
    state.contextCount = contexts;
    for (uint32_t lane = 0; lane < contexts; ++lane) {
        const Values values = initialValues(seed, lane);
        state.registers[0][lane] = values.r0;
        state.registers[1][lane] = values.r1;
        state.status[lane] = static_cast<uint32_t>(XECStatus::Running);
    }
}

void print(const char* name, uint32_t contexts, const BenchResult& result) {
    const uint64_t aggregateXIR = static_cast<uint64_t>(kSourceXIR) * contexts;
    const double throughput = result.timing.p50 == 0.0
        ? 0.0 : static_cast<double>(aggregateXIR) * 1000.0 / result.timing.p50;
    std::cout << std::left << std::setw(28) << name << std::right
              << std::setw(10) << contexts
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
    const auto source = makeProgram();
    constexpr uint32_t liveOut = 0x3U;

    XECExecutionPlanCache cache;
    std::shared_ptr<const XECCompiledProgram> program;
    std::string diagnostic;
    bool hit = false;
    if (!cache.getOrCompile(source, program, hit, diagnostic,
                            {.boundaryLiveRegisterMask = liveOut}) || !program) {
        std::cerr << diagnostic << '\n'; return 1;
    }
    XECCanonicalKernelPlan canonical;
    XECCanonicalAOTPlan aot;
    if (!buildXECCanonicalKernelPlan(*program, canonical, diagnostic) ||
        !buildXECCanonicalAOTPlan(*program, canonical, aot, diagnostic) ||
        aot.enabledRegions != 1 || aot.coveredOperations != kSourceXIR) {
        std::cerr << "canonical Recurrence8 coverage validation failed: " << diagnostic << '\n';
        return 2;
    }
    const auto capabilities = xecVectorCapabilities();
    if (capabilities.backend != XECVectorBackend::NEON128 || capabilities.lanes64 != 2) {
        std::cerr << "canonical batch benchmark requires NEON128\n"; return 3;
    }

    std::array<std::byte, 1> memory{};
    XECCanonicalAOTCPUExecutor executor;

    // Independent semantic validation for every requested width before timing.
    for (uint32_t contexts : {2U, 4U, 8U}) {
        XECVectorBatchState batch{};
        initializeBatch(batch, 0x123456789ULL, contexts);
        const auto result = executor.executePackedBatch(
            *program, canonical, aot, memory, batch, kSourceXIR);
        if (result.backend != XECVectorBackend::NEON128 ||
            result.contextCount != contexts || result.vectorCount != contexts / 2U ||
            result.kernelCoveredInstructionsPerContext != kSourceXIR) {
            std::cerr << "batch backend/coverage validation failed width=" << contexts << '\n';
            return 4;
        }
        for (uint32_t lane = 0; lane < contexts; ++lane) {
            const Values expected = reference(initialValues(0x123456789ULL, lane));
            if (result.status[lane] != XECStatus::BudgetExhausted ||
                batch.registers[0][lane] != expected.r0 ||
                batch.registers[1][lane] != expected.r1 ||
                batch.steps[lane] != kSourceXIR || batch.programCounter[lane] != kSourceXIR) {
                std::cerr << "batch semantic validation failed width=" << contexts
                          << " lane=" << lane << '\n';
                return 5;
            }
        }
    }

    std::array<XECMachineState, kExecutionsPerSample> scalarStates{};
    std::array<XECExecutionResult, kExecutionsPerSample> scalarResults{};
    size_t scalarSample = 0;
    const auto scalar = benchmarkPrepared(
        warmups, samples,
        [&](size_t sample) {
            scalarSample = sample;
            for (uint32_t i = 0; i < kExecutionsPerSample; ++i)
                initializeScalar(scalarStates[i], sample * kExecutionsPerSample + i);
        },
        [&]() {
            for (uint32_t i = 0; i < kExecutionsPerSample; ++i)
                scalarResults[i] = executor.execute(
                    *program, canonical, aot, memory, scalarStates[i], kSourceXIR);
        },
        [&]() {
            uint64_t hash = kHashOffset;
            for (uint32_t i = 0; i < kExecutionsPerSample; ++i) {
                if (scalarResults[i].status != XECStatus::BudgetExhausted) std::abort();
                hash = mix(hash, scalarStates[i].registers[0]);
                hash = mix(hash, scalarStates[i].registers[1]);
            }
            return hash ^ scalarSample * 0U;
        });

    const auto runBatchWidth = [&](uint32_t contexts) {
        struct Storage {
            std::array<XECVectorBatchState, kExecutionsPerSample> states{};
            std::array<XECCanonicalAOTBatchResult, kExecutionsPerSample> results{};
            size_t sample = 0;
        } storage;
        return benchmarkPrepared(
            warmups, samples,
            [&](size_t sample) {
                storage.sample = sample;
                for (uint32_t i = 0; i < kExecutionsPerSample; ++i)
                    initializeBatch(storage.states[i], sample * kExecutionsPerSample + i, contexts);
            },
            [&]() {
                for (uint32_t i = 0; i < kExecutionsPerSample; ++i)
                    storage.results[i] = executor.executePackedBatch(
                        *program, canonical, aot, memory, storage.states[i], kSourceXIR);
            },
            [&]() {
                uint64_t hash = kHashOffset;
                for (uint32_t i = 0; i < kExecutionsPerSample; ++i) {
                    const auto& result = storage.results[i];
                    if (result.backend != XECVectorBackend::NEON128 ||
                        result.contextCount != contexts || result.vectorCount != contexts / 2U ||
                        result.kernelCoveredInstructionsPerContext != kSourceXIR)
                        std::abort();
                    for (uint32_t lane = 0; lane < contexts; ++lane) {
                        if (result.status[lane] != XECStatus::BudgetExhausted) std::abort();
                        hash = mix(hash, storage.states[i].registers[0][lane]);
                        hash = mix(hash, storage.states[i].registers[1][lane]);
                    }
                }
                return hash ^ storage.sample * 0U;
            });
    };

    const auto x2 = runBatchWidth(2);
    const auto x4 = runBatchWidth(4);
    const auto x8 = runBatchWidth(8);

    const uint64_t expected1 = expectedChecksum(warmups, samples, 1);
    const uint64_t expected2 = expectedChecksum(warmups, samples, 2);
    const uint64_t expected4 = expectedChecksum(warmups, samples, 4);
    const uint64_t expected8 = expectedChecksum(warmups, samples, 8);
    const bool valid = scalar.checksum == expected1 && x2.checksum == expected2 &&
                       x4.checksum == expected4 && x8.checksum == expected8;
    if (!valid) {
        std::cerr << "canonical batch measured checksum validation failed\n";
        return 6;
    }

    std::cout << "MosaicXEC canonical multi-vector benchmark sourceXIR/context=" << kSourceXIR
              << " exec/sample=" << kExecutionsPerSample
              << " warmups=" << warmups << " samples=" << samples << '\n';
    std::cout << "semanticCrossCheck=true checksumValidation=true backend=NEON128"
              << " runtimeCodegen=false setupTimed=false valid=true"
              << " sourceCommit=" << MOSAICXEC_SOURCE_COMMIT << '\n';
    std::cout << std::left << std::setw(28) << "tier" << std::right
              << std::setw(10) << "contexts" << std::setw(12) << "min ns"
              << std::setw(12) << "p50 ns" << std::setw(12) << "p95 ns"
              << std::setw(12) << "p99 ns" << std::setw(12) << "max ns"
              << std::setw(18) << "M raw XIR/s agg" << '\n';
    print("canonical scalar x1", 1, scalar);
    print("canonical NEON batch x2", 2, x2);
    print("canonical NEON batch x4", 4, x4);
    print("canonical NEON batch x8", 8, x8);

    const auto throughput = [](const BenchResult& result, uint32_t contexts) {
        return result.timing.p50 == 0.0 ? 0.0 :
            static_cast<double>(kSourceXIR * contexts) * 1000.0 / result.timing.p50;
    };
    std::cout << "x2ThroughputM=" << throughput(x2, 2)
              << " x4ThroughputM=" << throughput(x4, 4)
              << " x8ThroughputM=" << throughput(x8, 8)
              << " x4SpeedupVsX2=" << (x4.timing.p50 == 0.0 ? 0.0 :
                    2.0 * x2.timing.p50 / x4.timing.p50)
              << " x8SpeedupVsX2=" << (x8.timing.p50 == 0.0 ? 0.0 :
                    4.0 * x2.timing.p50 / x8.timing.p50)
              << " valid=true\n";
    return 0;
}
