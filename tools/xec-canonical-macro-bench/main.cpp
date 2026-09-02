/* MosaicXEC four-macro-lane canonical benchmark. SPDX-License-Identifier: AGPL-3.0-only */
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
#include <mosaic/exec/XECCanonicalMacroLane.h>
#include <mosaic/exec/XECExecutionPlanCache.h>
#include <mosaic/exec/XECVectorBackend.h>

namespace {
using Clock = std::chrono::steady_clock;
using namespace mosaic::exec;

constexpr uint32_t kSourceXIR = 256;
constexpr uint32_t kContextsPerMacroLane = 8;
constexpr uint32_t kSustainedWaves = 32;
constexpr uint64_t kHashOffset = 1469598103934665603ULL;
constexpr uint64_t kHashPrime = 1099511628211ULL;
volatile uint64_t gSink = 0;

struct Values { uint64_t r0 = 0; uint64_t r1 = 0; };
struct Distribution { double min = 0, p50 = 0, p95 = 0, p99 = 0, max = 0; };
struct BenchResult {
    Distribution timing{};
    uint64_t checksum = 0;
    uint64_t dynamicXIRPerDispatch = 0;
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
    const uint64_t salt =
        0x9e3779b97f4a7c15ULL * (1U + lane + macro * 11U + wave * 37U);
    return {
        3U + seed * 0x100000001b3ULL + salt,
        5U + seed * 17U + (salt >> 7U),
    };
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
        const double f = position - static_cast<double>(low);
        return static_cast<double>(values[low]) * (1.0 - f) +
               static_cast<double>(values[high]) * f;
    };
    return {static_cast<double>(values.front()), at(.50), at(.95), at(.99),
            static_cast<double>(values.back())};
}

void initializeBatch(XECVectorBatchState& state, uint64_t seed,
                     uint32_t macro, uint32_t wave) noexcept {
    state = {};
    state.contextCount = kContextsPerMacroLane;
    for (uint32_t lane = 0; lane < kContextsPerMacroLane; ++lane) {
        const Values values = initialValues(seed, macro, wave, lane);
        state.registers[0][lane] = values.r0;
        state.registers[1][lane] = values.r1;
        state.status[lane] = static_cast<uint32_t>(XECStatus::Running);
    }
}

uint64_t expectedSample(uint64_t seed, uint32_t macros, uint32_t waves) noexcept {
    uint64_t hash = kHashOffset;
    for (uint32_t macro = 0; macro < macros; ++macro) {
        for (uint32_t wave = 0; wave < waves; ++wave) {
            for (uint32_t lane = 0; lane < kContextsPerMacroLane; ++lane) {
                const Values out = reference(initialValues(seed, macro, wave, lane));
                hash = mix(hash, out.r0);
                hash = mix(hash, out.r1);
            }
        }
    }
    return hash;
}

uint64_t actualSample(
    const std::array<std::vector<XECVectorBatchState>, 4>& states,
    uint32_t macros, uint32_t waves) noexcept {
    uint64_t hash = kHashOffset;
    for (uint32_t macro = 0; macro < macros; ++macro) {
        for (uint32_t wave = 0; wave < waves; ++wave) {
            const auto& state = states[macro][wave];
            for (uint32_t lane = 0; lane < kContextsPerMacroLane; ++lane) {
                hash = mix(hash, state.registers[0][lane]);
                hash = mix(hash, state.registers[1][lane]);
            }
        }
    }
    return hash;
}

void prepareStates(std::array<std::vector<XECVectorBatchState>, 4>& states,
                   uint64_t seed, uint32_t macros, uint32_t waves) {
    for (uint32_t macro = 0; macro < macros; ++macro) {
        states[macro].resize(waves);
        for (uint32_t wave = 0; wave < waves; ++wave)
            initializeBatch(states[macro][wave], seed, macro, wave);
    }
}

BenchResult runMacroTier(const XECCompiledProgram& program,
                         const XECCanonicalKernelPlan& canonical,
                         const XECCanonicalAOTPlan& aot,
                         std::span<std::byte> memory,
                         uint32_t macros, uint32_t waves,
                         size_t warmups, size_t samples) {
    std::vector<uint64_t> expected(samples);
    for (size_t i = 0; i < samples; ++i)
        expected[i] = expectedSample(i + warmups, macros, waves);

    std::array<std::vector<XECVectorBatchState>, 4> states{};
    std::array<XECCanonicalMacroLaneSubmission, 4> submissions{};
    XECCanonicalMacroLanePool pool({.waitMode = XECCanonicalMacroLaneWaitMode::Spin});

    const auto prepare = [&](uint64_t seed) {
        prepareStates(states, seed, macros, waves);
        for (uint32_t macro = 0; macro < macros; ++macro) {
            submissions[macro] = {
                .states = states[macro].data(),
                .stateCount = states[macro].size(),
            };
        }
    };

    for (size_t i = 0; i < warmups; ++i) {
        prepare(i);
        const auto result = pool.execute(
            program, canonical, aot, memory,
            std::span<const XECCanonicalMacroLaneSubmission>(submissions.data(), macros),
            kSourceXIR);
        if (!result.succeeded()) std::abort();
        gSink = mix(gSink, actualSample(states, macros, waves) ^ i);
    }

    std::vector<uint64_t> timings;
    timings.reserve(samples);
    uint64_t checksum = kHashOffset;
    bool valid = true;
    const uint64_t expectedDynamic = static_cast<uint64_t>(macros) * waves *
        kContextsPerMacroLane * kSourceXIR;

    for (size_t i = 0; i < samples; ++i) {
        const uint64_t seed = i + warmups;
        prepare(seed);
        const auto start = Clock::now();
        const auto result = pool.execute(
            program, canonical, aot, memory,
            std::span<const XECCanonicalMacroLaneSubmission>(submissions.data(), macros),
            kSourceXIR);
        const auto end = Clock::now();
        const uint64_t actual = actualSample(states, macros, waves);
        valid = valid && result.succeeded() &&
            result.activeMacroLanes == macros &&
            result.dynamicInstructions == expectedDynamic &&
            actual == expected[i];
        checksum = mix(checksum, actual ^ i);
        gSink = mix(gSink, actual + i);
        timings.push_back(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()));
    }
    return {summarize(std::move(timings)), checksum, expectedDynamic, valid};
}

BenchResult runDirectX8(const XECCompiledProgram& program,
                        const XECCanonicalKernelPlan& canonical,
                        const XECCanonicalAOTPlan& aot,
                        std::span<std::byte> memory,
                        uint32_t waves,
                        size_t warmups, size_t samples) {
    std::vector<uint64_t> expected(samples);
    for (size_t i = 0; i < samples; ++i)
        expected[i] = expectedSample(i + warmups, 1, waves);

    std::array<std::vector<XECVectorBatchState>, 4> states{};
    XECCanonicalAOTCPUExecutor executor;
    const auto prepare = [&](uint64_t seed) { prepareStates(states, seed, 1, waves); };

    for (size_t i = 0; i < warmups; ++i) {
        prepare(i);
        for (uint32_t wave = 0; wave < waves; ++wave) {
            const auto result = executor.executePackedBatch(
                program, canonical, aot, memory, states[0][wave], kSourceXIR);
            if (result.backend != XECVectorBackend::NEON128 ||
                result.kernelCoveredInstructionsPerContext != kSourceXIR) std::abort();
        }
        gSink = mix(gSink, actualSample(states, 1, waves) ^ i);
    }

    std::vector<uint64_t> timings;
    timings.reserve(samples);
    uint64_t checksum = kHashOffset;
    bool valid = true;
    const uint64_t expectedDynamic = static_cast<uint64_t>(waves) *
        kContextsPerMacroLane * kSourceXIR;

    for (size_t i = 0; i < samples; ++i) {
        prepare(i + warmups);
        bool runValid = true;
        const auto start = Clock::now();
        for (uint32_t wave = 0; wave < waves; ++wave) {
            const auto result = executor.executePackedBatch(
                program, canonical, aot, memory, states[0][wave], kSourceXIR);
            runValid = runValid && result.backend == XECVectorBackend::NEON128 &&
                result.contextCount == kContextsPerMacroLane &&
                result.kernelCoveredInstructionsPerContext == kSourceXIR;
        }
        const auto end = Clock::now();
        const uint64_t actual = actualSample(states, 1, waves);
        valid = valid && runValid && actual == expected[i];
        checksum = mix(checksum, actual ^ i);
        gSink = mix(gSink, actual + i);
        timings.push_back(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()));
    }
    return {summarize(std::move(timings)), checksum, expectedDynamic, valid};
}

double throughputM(const BenchResult& result) noexcept {
    return result.timing.p50 == 0.0 ? 0.0 :
        static_cast<double>(result.dynamicXIRPerDispatch) * 1000.0 / result.timing.p50;
}

void print(const char* tier, uint32_t macros, uint32_t waves,
           const BenchResult& result) {
    std::cout << std::left << std::setw(30) << tier << std::right
              << std::setw(8) << macros << std::setw(8) << waves
              << std::setw(12) << std::fixed << std::setprecision(2) << result.timing.min
              << std::setw(12) << result.timing.p50
              << std::setw(12) << result.timing.p95
              << std::setw(12) << result.timing.p99
              << std::setw(12) << result.timing.max
              << std::setw(18) << std::setprecision(1) << throughputM(result)
              << std::setw(10) << (result.valid ? "true" : "false") << '\n';
}
}  // namespace

int main(int argc, char** argv) {
    const size_t samples = argc > 1 ? parseCount(argv[1], 5000) : 5000;
    const size_t warmups = argc > 2 ? parseCount(argv[2], 500) : 500;
    const auto source = makeProgram();

    XECExecutionPlanCache cache;
    std::shared_ptr<const XECCompiledProgram> program;
    std::string diagnostic;
    bool hit = false;
    if (!cache.getOrCompile(source, program, hit, diagnostic,
                            {.boundaryLiveRegisterMask = 0x3U}) || !program) {
        std::cerr << diagnostic << '\n'; return 1;
    }
    XECCanonicalKernelPlan canonical;
    XECCanonicalAOTPlan aot;
    if (!buildXECCanonicalKernelPlan(*program, canonical, diagnostic) ||
        !buildXECCanonicalAOTPlan(*program, canonical, aot, diagnostic) ||
        aot.enabledRegions != 1 || aot.coveredOperations != kSourceXIR) {
        std::cerr << "canonical coverage validation failed: " << diagnostic << '\n';
        return 2;
    }
    const auto capabilities = xecVectorCapabilities();
    if (capabilities.backend != XECVectorBackend::NEON128 || capabilities.lanes64 != 2) {
        std::cerr << "macro-lane benchmark requires NEON128\n"; return 3;
    }

    std::array<std::byte, 1> memory{};

    // Fixed preflight cross-check before the timed workloads.
    std::array<std::vector<XECVectorBatchState>, 4> preflightStates{};
    prepareStates(preflightStates, 0x123456789ULL, 4, 1);
    std::array<XECCanonicalMacroLaneSubmission, 4> preflightSubmissions{};
    for (uint32_t macro = 0; macro < 4; ++macro)
        preflightSubmissions[macro] = {preflightStates[macro].data(), 1};
    XECCanonicalMacroLanePool preflightPool;
    if (!preflightPool.firstLaneRunsInline() ||
        preflightPool.persistentWorkerCount() != 3) {
        std::cerr << "macro-lane hierarchy validation failed\n"; return 4;
    }
    const auto preflight = preflightPool.execute(
        *program, canonical, aot, memory, preflightSubmissions, kSourceXIR);
    if (!preflight.succeeded() || preflight.dynamicInstructions != 32U * kSourceXIR ||
        actualSample(preflightStates, 4, 1) != expectedSample(0x123456789ULL, 4, 1)) {
        std::cerr << "macro-lane semantic preflight failed\n"; return 4;
    }

    const auto direct = runDirectX8(
        *program, canonical, aot, memory, kSustainedWaves, warmups, samples);
    const auto macro1 = runMacroTier(
        *program, canonical, aot, memory, 1, kSustainedWaves, warmups, samples);
    const auto macro2 = runMacroTier(
        *program, canonical, aot, memory, 2, kSustainedWaves, warmups, samples);
    const auto macro3 = runMacroTier(
        *program, canonical, aot, memory, 3, kSustainedWaves, warmups, samples);
    const auto macro4 = runMacroTier(
        *program, canonical, aot, memory, 4, kSustainedWaves, warmups, samples);
    const auto macro4Single = runMacroTier(
        *program, canonical, aot, memory, 4, 1, warmups, samples);

    const bool valid = direct.valid && macro1.valid && macro2.valid && macro3.valid &&
        macro4.valid && macro4Single.valid;
    const double x2Speedup = throughputM(macro1) == 0.0 ? 0.0 :
        throughputM(macro2) / throughputM(macro1);
    const double x3Speedup = throughputM(macro1) == 0.0 ? 0.0 :
        throughputM(macro3) / throughputM(macro1);
    const double x4Speedup = throughputM(macro1) == 0.0 ? 0.0 :
        throughputM(macro4) / throughputM(macro1);
    const double x3Efficiency = x3Speedup / 3.0;
    const double x4Efficiency = x4Speedup / 4.0;
    const double macroLayerFraction = throughputM(direct) == 0.0 ? 0.0 :
        throughputM(macro1) / throughputM(direct);

    std::cout << "MosaicXEC canonical macro-lane benchmark"
              << " sourceXIR/context=" << kSourceXIR
              << " contexts/macroLane=" << kContextsPerMacroLane
              << " maxMacroLanes=" << kXECCanonicalMacroLaneCount
              << " persistentWorkers=" << kXECCanonicalMacroLanePersistentWorkerCount
              << " sustainedWaves=" << kSustainedWaves
              << " warmups=" << warmups << " samples=" << samples << '\n';
    std::cout << "validation semanticCrossCheck=true checksumValidation=true"
              << " runtimeCodegen=false backend=NEON128 workerWait=spin"
              << " callerInlineLane0=true workerQoS=creator"
              << " setupTimed=false prevalidationTimed=true valid="
              << (valid ? "true" : "false") << '\n';
    std::cout << std::left << std::setw(30) << "tier" << std::right
              << std::setw(8) << "macro" << std::setw(8) << "waves"
              << std::setw(12) << "min ns" << std::setw(12) << "p50 ns"
              << std::setw(12) << "p95 ns" << std::setw(12) << "p99 ns"
              << std::setw(12) << "max ns" << std::setw(18) << "M raw XIR/s"
              << std::setw(10) << "valid" << '\n';
    print("direct canonical x8", 1, kSustainedWaves, direct);
    print("macro x1 (8 ctx)", 1, kSustainedWaves, macro1);
    print("macro x2 (16 ctx)", 2, kSustainedWaves, macro2);
    print("macro x3 (24 ctx)", 3, kSustainedWaves, macro3);
    print("macro x4 (32 ctx)", 4, kSustainedWaves, macro4);
    print("macro x4 single-wave", 4, 1, macro4Single);

    std::cout << "macroX2SpeedupVsX1=" << x2Speedup
              << " macroX3SpeedupVsX1=" << x3Speedup
              << " macroX4SpeedupVsX1=" << x4Speedup
              << " macroX3ParallelEfficiency=" << x3Efficiency
              << " macroX4ParallelEfficiency=" << x4Efficiency
              << " macroLayerThroughputFractionOfDirectX8=" << macroLayerFraction
              << " theoreticalLinearCeilingMXIRs=" << 17874.3 * 4.0
              << " sink=" << gSink << '\n';

    std::cout << "{\"benchmark\":\"canonical-macro-lanes\""
              << ",\"sourceXIRPerContext\":" << kSourceXIR
              << ",\"contextsPerMacroLane\":" << kContextsPerMacroLane
              << ",\"maxMacroLanes\":4"
              << ",\"persistentWorkers\":3"
              << ",\"callerInlineLane0\":true"
              << ",\"workerQoS\":\"creator\""
              << ",\"sustainedWaves\":" << kSustainedWaves
              << ",\"workerWait\":\"spin\""
              << ",\"setupTimed\":false,\"prevalidationTimed\":true"
              << ",\"runtimeCodegen\":false"
              << ",\"semanticCrossCheck\":true,\"checksumValidation\":true"
              << ",\"macroX2SpeedupVsX1\":" << x2Speedup
              << ",\"macroX3SpeedupVsX1\":" << x3Speedup
              << ",\"macroX4SpeedupVsX1\":" << x4Speedup
              << ",\"macroX3ParallelEfficiency\":" << x3Efficiency
              << ",\"macroX4ParallelEfficiency\":" << x4Efficiency
              << ",\"macroLayerThroughputFractionOfDirectX8\":" << macroLayerFraction
              << ",\"valid\":" << (valid ? "true" : "false")
              << ",\"sourceCommit\":\""
#ifdef MOSAICXEC_SOURCE_COMMIT
              << MOSAICXEC_SOURCE_COMMIT
#else
              << "unknown"
#endif
              << "\"}\n";
    return valid ? 0 : 5;
}
