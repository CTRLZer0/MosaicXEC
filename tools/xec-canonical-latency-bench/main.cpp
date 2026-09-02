/*
 * MosaicXEC — canonical x8 latency / dual-pipe benchmark
 * Copyright (C) 2026 Mosaic contributors.
 * SPDX-License-Identifier: AGPL-3.0-only
 */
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
#include <span>
#include <string>
#include <vector>

#include <mosaic/exec/XECCanonicalAOTExecutor.h>
#include <mosaic/exec/XECCanonicalKernelPlan.h>
#include <mosaic/exec/XECCanonicalMacroLane.h>
#include <mosaic/exec/XECExecutionPlanCache.h>
#include <mosaic/exec/XECVectorBackend.h>

namespace {
using Clock = std::chrono::steady_clock;
using namespace mosaic::exec;

constexpr uint32_t kSourceXIR = 256;
constexpr uint32_t kContexts = 8;
constexpr uint32_t kSustainedWaves = 32;
constexpr uint32_t kMacroWidth = 3;
constexpr uint64_t kHashOffset = 1469598103934665603ULL;
constexpr uint64_t kHashPrime = 1099511628211ULL;
volatile uint64_t gSink = 0;

struct Values { uint64_t r0 = 0; uint64_t r1 = 0; };
struct Distribution { double min = 0, p50 = 0, p95 = 0, p99 = 0, max = 0; };
struct BenchResult {
    Distribution timing{};
    uint64_t dynamicXIR = 0;
    uint32_t waves = 0;
    bool valid = false;
};

uint64_t mix(uint64_t hash, uint64_t value) noexcept {
    value ^= value >> 33U;
    value *= 0xff51afd7ed558ccdULL;
    value ^= value >> 33U;
    return (hash ^ value) * kHashPrime;
}

Values initialValues(uint64_t seed, uint32_t macro, uint32_t wave,
                     uint32_t lane) noexcept {
    const uint64_t salt = 0x9e3779b97f4a7c15ULL *
        (1U + lane + macro * 11U + wave * 37U);
    return {
        3U + seed * 0x100000001b3ULL + salt,
        5U + seed * 17U + (salt >> 7U),
    };
}

Values reference(Values state) noexcept {
    for (uint32_t i = 0; i < 32; ++i) {
        const uint64_t sum = state.r0 + state.r1;
        uint64_t temp = sum ^ state.r1;
        temp <<= (state.r1 & 63U);
        temp |= sum;
        temp -= state.r1;
        temp &= state.r0;
        state.r0 = temp + sum;
        state.r1 ^= state.r0;
    }
    return state;
}

XIRInstruction op(XIROpcode code, uint32_t d, uint32_t a, uint32_t b) {
    return {static_cast<uint32_t>(code), d, a, b, 0};
}

std::vector<XIRInstruction> makeProgram() {
    std::vector<XIRInstruction> source;
    source.reserve(kSourceXIR);
    for (uint32_t i = 0; i < 32; ++i) {
        source.push_back(op(XIROpcode::Add, 2, 0, 1));
        source.push_back(op(XIROpcode::BitXor, 3, 2, 1));
        source.push_back(op(XIROpcode::ShiftLeft, 4, 3, 1));
        source.push_back(op(XIROpcode::BitOr, 5, 4, 2));
        source.push_back(op(XIROpcode::Subtract, 6, 5, 1));
        source.push_back(op(XIROpcode::BitAnd, 7, 6, 0));
        source.push_back(op(XIROpcode::Add, 0, 7, 2));
        source.push_back(op(XIROpcode::BitXor, 1, 1, 0));
    }
    return source;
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

Distribution summarize(std::vector<uint64_t> values) {
    std::sort(values.begin(), values.end());
    const auto at = [&](double p) {
        const double position = p * static_cast<double>(values.size() - 1);
        const size_t low = static_cast<size_t>(position);
        const size_t high = std::min(low + 1, values.size() - 1);
        const double f = position - static_cast<double>(low);
        return static_cast<double>(values[low]) * (1.0 - f) +
               static_cast<double>(values[high]) * f;
    };
    return {static_cast<double>(values.front()), at(.50), at(.95), at(.99),
            static_cast<double>(values.back())};
}

void initialize(XECVectorBatchState& state, uint64_t seed,
                uint32_t macro, uint32_t wave) noexcept {
    state = {};
    state.contextCount = kContexts;
    for (uint32_t lane = 0; lane < kContexts; ++lane) {
        const Values values = initialValues(seed, macro, wave, lane);
        state.registers[0][lane] = values.r0;
        state.registers[1][lane] = values.r1;
        state.status[lane] = static_cast<uint32_t>(XECStatus::Running);
    }
}

void prepare(std::array<std::vector<XECVectorBatchState>, kMacroWidth>& states,
             uint64_t seed, uint32_t macros, uint32_t waves) {
    for (uint32_t macro = 0; macro < macros; ++macro) {
        states[macro].resize(waves);
        for (uint32_t wave = 0; wave < waves; ++wave)
            initialize(states[macro][wave], seed, macro, wave);
    }
}

uint64_t expectedHash(uint64_t seed, uint32_t macros, uint32_t waves) noexcept {
    uint64_t hash = kHashOffset;
    for (uint32_t macro = 0; macro < macros; ++macro) {
        for (uint32_t wave = 0; wave < waves; ++wave) {
            for (uint32_t lane = 0; lane < kContexts; ++lane) {
                const Values out = reference(initialValues(seed, macro, wave, lane));
                hash = mix(hash, out.r0);
                hash = mix(hash, out.r1);
            }
        }
    }
    return hash;
}

uint64_t actualHash(
    const std::array<std::vector<XECVectorBatchState>, kMacroWidth>& states,
    uint32_t macros, uint32_t waves) noexcept {
    uint64_t hash = kHashOffset;
    for (uint32_t macro = 0; macro < macros; ++macro) {
        for (uint32_t wave = 0; wave < waves; ++wave) {
            const auto& state = states[macro][wave];
            for (uint32_t lane = 0; lane < kContexts; ++lane) {
                hash = mix(hash, state.registers[0][lane]);
                hash = mix(hash, state.registers[1][lane]);
            }
        }
    }
    return hash;
}

const char* modeName(XECCanonicalAOTX8Mode mode) noexcept {
    switch (mode) {
        case XECCanonicalAOTX8Mode::Vector4: return "4V";
        case XECCanonicalAOTX8Mode::HybridVector3Scalar2: return "3V+2S";
        case XECCanonicalAOTX8Mode::HybridVector2Scalar4: return "2V+4S";
    }
    return "?";
}

BenchResult runPreparedSingle(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& aot,
    const XECCanonicalAOTBatchPath& path,
    XECCanonicalAOTX8Mode mode,
    size_t warmups, size_t samples) {
    XECCanonicalAOTCPUExecutor executor;
    std::vector<uint64_t> timings;
    timings.reserve(samples);
    bool valid = true;

    for (size_t i = 0; i < warmups; ++i) {
        XECVectorBatchState state;
        initialize(state, i, 0, 0);
        const auto result = executor.executePreparedPackedBatch(
            program, canonical, aot, path, state, mode);
        if (!result.completed) std::abort();
        gSink = mix(gSink, state.registers[0][0] ^ i);
    }

    for (size_t i = 0; i < samples; ++i) {
        XECVectorBatchState state;
        const uint64_t seed = i + warmups;
        initialize(state, seed, 0, 0);
        const uint64_t expected = expectedHash(seed, 1, 1);
        const auto start = Clock::now();
        const auto result = executor.executePreparedPackedBatch(
            program, canonical, aot, path, state, mode);
        const auto end = Clock::now();
        std::array<std::vector<XECVectorBatchState>, kMacroWidth> wrapped{};
        wrapped[0].push_back(state);
        const uint64_t actual = actualHash(wrapped, 1, 1);
        valid = valid && result.completed && result.usedVectorBackend() &&
            result.kernelCoveredInstructionsPerContext == kSourceXIR &&
            actual == expected;
        gSink = mix(gSink, actual + i);
        timings.push_back(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()));
    }

    return {summarize(std::move(timings)),
            static_cast<uint64_t>(kContexts) * kSourceXIR, 1, valid};
}

BenchResult runPreparedStream(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& aot,
    const XECCanonicalAOTBatchPath& path,
    XECCanonicalAOTX8Mode mode,
    size_t warmups, size_t samples) {
    XECCanonicalAOTCPUExecutor executor;
    std::array<std::vector<XECVectorBatchState>, kMacroWidth> states{};
    std::vector<uint64_t> timings;
    timings.reserve(samples);
    bool valid = true;

    for (size_t i = 0; i < warmups; ++i) {
        prepare(states, i, 1, kSustainedWaves);
        const auto result = executor.executePreparedPackedStream(
            program, canonical, aot, path, states[0], mode);
        if (!result.completed) std::abort();
        gSink = mix(gSink, actualHash(states, 1, kSustainedWaves) ^ i);
    }

    for (size_t i = 0; i < samples; ++i) {
        const uint64_t seed = i + warmups;
        prepare(states, seed, 1, kSustainedWaves);
        const uint64_t expected = expectedHash(seed, 1, kSustainedWaves);
        const auto start = Clock::now();
        const auto result = executor.executePreparedPackedStream(
            program, canonical, aot, path, states[0], mode);
        const auto end = Clock::now();
        const uint64_t actual = actualHash(states, 1, kSustainedWaves);
        valid = valid && result.completed &&
            result.completedBatches == kSustainedWaves && actual == expected;
        gSink = mix(gSink, actual + i);
        timings.push_back(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()));
    }

    return {summarize(std::move(timings)),
            static_cast<uint64_t>(kContexts) * kSourceXIR * kSustainedWaves,
            kSustainedWaves, valid};
}

BenchResult runMacroX3(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& aot,
    std::span<std::byte> memory,
    XECCanonicalAOTX8Mode mode,
    size_t warmups, size_t samples) {
    XECCanonicalMacroLanePool pool({
        .waitMode = XECCanonicalMacroLaneWaitMode::Spin,
        .x8Mode = mode,
    });
    std::array<std::vector<XECVectorBatchState>, kMacroWidth> states{};
    std::array<XECCanonicalMacroLaneSubmission, kMacroWidth> submissions{};
    std::vector<uint64_t> timings;
    timings.reserve(samples);
    bool valid = true;

    const auto prepareRun = [&](uint64_t seed) {
        prepare(states, seed, kMacroWidth, kSustainedWaves);
        for (uint32_t macro = 0; macro < kMacroWidth; ++macro) {
            submissions[macro] = {
                .states = states[macro].data(),
                .stateCount = states[macro].size(),
            };
        }
    };

    for (size_t i = 0; i < warmups; ++i) {
        prepareRun(i);
        const auto result = pool.execute(
            program, canonical, aot, memory, submissions, kSourceXIR);
        if (!result.succeeded()) std::abort();
        gSink = mix(gSink, actualHash(states, kMacroWidth, kSustainedWaves) ^ i);
    }

    const uint64_t expectedDynamic = static_cast<uint64_t>(kMacroWidth) *
        kSustainedWaves * kContexts * kSourceXIR;
    for (size_t i = 0; i < samples; ++i) {
        const uint64_t seed = i + warmups;
        prepareRun(seed);
        const uint64_t expected = expectedHash(seed, kMacroWidth, kSustainedWaves);
        const auto start = Clock::now();
        const auto result = pool.execute(
            program, canonical, aot, memory, submissions, kSourceXIR);
        const auto end = Clock::now();
        const uint64_t actual = actualHash(states, kMacroWidth, kSustainedWaves);
        valid = valid && result.succeeded() &&
            result.activeMacroLanes == kMacroWidth &&
            result.dynamicInstructions == expectedDynamic && actual == expected;
        gSink = mix(gSink, actual + i);
        timings.push_back(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()));
    }

    return {summarize(std::move(timings)), expectedDynamic,
            kSustainedWaves, valid};
}

double throughputM(const BenchResult& result) noexcept {
    return result.timing.p50 == 0.0 ? 0.0 :
        static_cast<double>(result.dynamicXIR) * 1000.0 / result.timing.p50;
}

double perWaveP50(const BenchResult& result) noexcept {
    return result.waves == 0 ? 0.0 : result.timing.p50 / result.waves;
}

void print(const std::string& tier, const BenchResult& result) {
    std::cout << std::left << std::setw(30) << tier << std::right
              << std::setw(11) << std::fixed << std::setprecision(2) << result.timing.min
              << std::setw(11) << result.timing.p50
              << std::setw(11) << result.timing.p95
              << std::setw(11) << result.timing.p99
              << std::setw(11) << result.timing.max
              << std::setw(14) << perWaveP50(result)
              << std::setw(18) << std::setprecision(1) << throughputM(result)
              << std::setw(9) << (result.valid ? "true" : "false") << '\n';
}

}  // namespace

int main(int argc, char** argv) {
    const size_t samples = argc > 1 ? parseCount(argv[1], 5000) : 5000;
    const size_t warmups = argc > 2 ? parseCount(argv[2], 500) : 500;

    XECExecutionPlanCache cache;
    std::shared_ptr<const XECCompiledProgram> program;
    std::string diagnostic;
    bool hit = false;
    if (!cache.getOrCompile(makeProgram(), program, hit, diagnostic,
                            {.boundaryLiveRegisterMask = 0x3U}) || !program) {
        std::cerr << diagnostic << '\n';
        return 1;
    }
    XECCanonicalKernelPlan canonical;
    XECCanonicalAOTPlan aot;
    if (!buildXECCanonicalKernelPlan(*program, canonical, diagnostic) ||
        !buildXECCanonicalAOTPlan(*program, canonical, aot, diagnostic)) {
        std::cerr << diagnostic << '\n';
        return 2;
    }
    XECCanonicalAOTBatchPath path;
    if (!buildXECCanonicalAOTBatchPath(
            *program, canonical, aot, 0, kSourceXIR, path, diagnostic)) {
        std::cerr << diagnostic << '\n';
        return 3;
    }
    const auto capabilities = xecVectorCapabilities();
    if (capabilities.backend != XECVectorBackend::NEON128 ||
        capabilities.lanes64 != 2) {
        std::cerr << "latency benchmark requires NEON128\n";
        return 4;
    }

    std::array<std::byte, 1> memory{};
    constexpr XECCanonicalAOTX8Mode modes[] = {
        XECCanonicalAOTX8Mode::Vector4,
        XECCanonicalAOTX8Mode::HybridVector3Scalar2,
        XECCanonicalAOTX8Mode::HybridVector2Scalar4,
    };

    std::cout << "sourceCommit=" << MOSAICXEC_SOURCE_COMMIT << '\n'
              << "sourceXIRPerContext=" << kSourceXIR << '\n'
              << "contextsPerX8=" << kContexts << '\n'
              << "macroWidth=" << kMacroWidth << '\n'
              << "sustainedWaves=" << kSustainedWaves << '\n'
              << "runtimeCodegen=false\n"
              << "setupTimed=false\n"
              << "semanticCrossCheck=true\n"
              << "checksumValidation=true\n\n";

    std::cout << std::left << std::setw(30) << "tier" << std::right
              << std::setw(11) << "min ns"
              << std::setw(11) << "p50 ns"
              << std::setw(11) << "p95 ns"
              << std::setw(11) << "p99 ns"
              << std::setw(11) << "max ns"
              << std::setw(14) << "p50/wave"
              << std::setw(18) << "raw XIR/s M"
              << std::setw(9) << "valid" << '\n';

    bool allValid = true;
    double bestMacroThroughput = 0.0;
    double bestMacroWave = 0.0;
    const char* bestMode = "none";

    for (const auto mode : modes) {
        const auto single = runPreparedSingle(
            *program, canonical, aot, path, mode, warmups, samples);
        print(std::string("prepared single ") + modeName(mode), single);
        allValid = allValid && single.valid;
    }
    for (const auto mode : modes) {
        const auto stream = runPreparedStream(
            *program, canonical, aot, path, mode, warmups, samples);
        print(std::string("prepared stream32 ") + modeName(mode), stream);
        allValid = allValid && stream.valid;
    }
    for (const auto mode : modes) {
        const auto macro = runMacroX3(
            *program, canonical, aot, memory, mode, warmups, samples);
        print(std::string("macro x3 stream32 ") + modeName(mode), macro);
        allValid = allValid && macro.valid;
        const double throughput = throughputM(macro);
        if (throughput > bestMacroThroughput) {
            bestMacroThroughput = throughput;
            bestMacroWave = perWaveP50(macro);
            bestMode = modeName(mode);
        }
    }

    std::cout << "\nbestMacroX3Mode=" << bestMode << '\n'
              << "bestMacroX3AggregateRawXIRsM=" << std::fixed
              << std::setprecision(1) << bestMacroThroughput << '\n'
              << "bestMacroX3P50PerWaveNs=" << std::setprecision(2)
              << bestMacroWave << '\n'
              << "target50BGate="
              << (bestMacroThroughput >= 50000.0 ? "PASS" : "FAIL") << '\n'
              << "target70nsGate="
              << (bestMacroWave <= 70.0 ? "PASS" : "FAIL") << '\n'
              << "target88BGate="
              << (bestMacroThroughput >= 88000.0 ? "PASS" : "FAIL") << '\n'
              << "valid=" << (allValid ? "true" : "false") << '\n'
              << "sink=" << gSink << '\n';

    return allValid ? 0 : 5;
}
