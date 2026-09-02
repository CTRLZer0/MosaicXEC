/* MosaicXEC mixed emulator-trace benchmark. SPDX-License-Identifier: AGPL-3.0-only */
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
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
constexpr uint32_t kSourceXIR = 256;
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
                       const std::array<std::byte, 8>& memory,
                       uint32_t liveOutMask) {
    uint64_t hash = kHashOffset;
    for (uint32_t reg = 0; reg < 32; ++reg) {
        if ((liveOutMask & (uint32_t{1} << reg)) != 0)
            hash = mix(hash, state.registers[reg]);
    }
    hash = mix(hash, state.programCounter);
    hash = mix(hash, state.steps);
    hash = mix(hash, state.predicate);
    hash = mix(hash, state.status);
    for (const auto byte : memory)
        hash = mix(hash, std::to_integer<uint8_t>(byte));
    return hash;
}

void beginNativeInstruction(XECMachineState& state, uint64_t pc) noexcept {
    state.programCounter = pc + 1;
    ++state.steps;
}

void executeNativeRecurrence(XECMachineState& state, uint64_t& pc,
                             uint32_t repeats) noexcept {
    for (uint32_t iteration = 0; iteration < repeats; ++iteration) {
        const uint64_t r2 = state.registers[0] + state.registers[1];
        beginNativeInstruction(state, pc++);
        state.registers[2] = r2;
        const uint64_t r3 = r2 ^ state.registers[1];
        beginNativeInstruction(state, pc++);
        state.registers[3] = r3;
        const uint64_t r4 = r3 << (state.registers[1] & 63U);
        beginNativeInstruction(state, pc++);
        state.registers[4] = r4;
        const uint64_t r5 = r4 | r2;
        beginNativeInstruction(state, pc++);
        state.registers[5] = r5;
        const uint64_t r6 = r5 - state.registers[1];
        beginNativeInstruction(state, pc++);
        state.registers[6] = r6;
        const uint64_t r7 = r6 & state.registers[0];
        beginNativeInstruction(state, pc++);
        state.registers[7] = r7;
        const uint64_t next0 = r7 + r2;
        beginNativeInstruction(state, pc++);
        state.registers[0] = next0;
        const uint64_t next1 = state.registers[1] ^ state.registers[0];
        beginNativeInstruction(state, pc++);
        state.registers[1] = next1;
    }
}

void executeNativeReference(XECMachineState& state,
                            std::array<std::byte, 8>& memory) noexcept {
    uint64_t pc = 0;
    for (uint32_t segment = 0; segment < 3; ++segment) {
        executeNativeRecurrence(state, pc, 8);
        uint64_t loaded = 0;
        std::memcpy(&loaded, memory.data() + state.registers[8], sizeof(loaded));
        beginNativeInstruction(state, pc++);
        state.registers[9] = loaded;
        state.registers[9] += state.registers[0];
        beginNativeInstruction(state, pc++);
        std::memcpy(memory.data() + state.registers[8], &state.registers[9],
                    sizeof(state.registers[9]));
        beginNativeInstruction(state, pc++);
        state.predicate = state.registers[9] == state.registers[10] ? 1U : 0U;
        beginNativeInstruction(state, pc++);
        const uint64_t fallthrough = pc + 1;
        beginNativeInstruction(state, pc++);
        if (state.predicate != 0)
            state.programCounter = fallthrough;
    }
    executeNativeRecurrence(state, pc, 6);
    beginNativeInstruction(state, pc);
    state.status = static_cast<uint32_t>(XECStatus::Halted);
}

bool sameState(const XECMachineState& a, const XECMachineState& b,
               const std::array<std::byte, 8>& aMemory,
               const std::array<std::byte, 8>& bMemory,
               uint32_t liveOutMask) noexcept {
    for (uint32_t reg = 0; reg < 32; ++reg) {
        if ((liveOutMask & (uint32_t{1} << reg)) != 0 &&
            a.registers[reg] != b.registers[reg])
            return false;
    }
    return a.programCounter == b.programCounter && a.steps == b.steps &&
           a.predicate == b.predicate && a.status == b.status &&
           std::memcmp(aMemory.data(), bMemory.data(), aMemory.size()) == 0;
}

void print(const char* name, const char* classification,
           const BenchResult& result, uint64_t xir) {
    const double throughput = result.timing.p50 == 0.0
        ? 0.0 : static_cast<double>(xir) * 1000.0 / result.timing.p50;
    std::cout << std::left << std::setw(30) << name
              << std::setw(14) << classification << std::right
              << std::setw(12) << std::fixed << std::setprecision(2) << result.timing.min
              << std::setw(12) << result.timing.p50
              << std::setw(12) << result.timing.p95
              << std::setw(12) << result.timing.p99
              << std::setw(12) << result.timing.max
              << std::setw(18) << std::setprecision(1) << throughput << '\n';
}

double throughputFor(const BenchResult& result, uint64_t xir) noexcept {
    return result.timing.p50 == 0.0
        ? 0.0 : static_cast<double>(xir) * 1000.0 / result.timing.p50;
}
}

int main(int argc, char** argv) {
    const size_t samples = argc > 1 ? parseCount(argv[1], 5000) : 5000;
    const size_t warmups = argc > 2 ? parseCount(argv[2], 500) : 500;
    const auto source = makeMixedTrace();
    if (source.size() != kSourceXIR) {
        std::cerr << "mixed trace must remain exactly 256 XIR\n";
        return 1;
    }

    constexpr uint32_t liveOut =
        (uint32_t{1} << 0) | (uint32_t{1} << 1) | (uint32_t{1} << 8) |
        (uint32_t{1} << 9) | (uint32_t{1} << 10);
    XECExecutionEngine engine;
    XECPreparedProgram regionFallback;
    XECPreparedProgram prepared;
    std::string diagnostic;
    if (!engine.prepare(
            source, regionFallback, diagnostic,
            {.boundaryLiveRegisterMask = liveOut,
             .enableCanonicalAOT = true,
             .enableDispatchlessWaves = true,
             .enablePreparedTraceFastPath = false,
             .enableTraceRegisterResidency = true,
             .fallbackSliceInstructions = 32}) ||
        !engine.prepare(
            source, prepared, diagnostic,
            {.boundaryLiveRegisterMask = liveOut,
             .enableCanonicalAOT = true,
             .enableDispatchlessWaves = true,
             .enablePreparedTraceFastPath = true,
             .enableTraceRegisterResidency = true,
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
    XECPreparedExecutionTelemetry representativeTelemetry{};
    XECPreparedExecutionTelemetry representativeFallbackTelemetry{};
    for (uint64_t seed : {0ULL, 1ULL, 0x123456789ULL, 0xfedcba987ULL}) {
        XECMachineState expected{}, fallback{}, actual{}, native{};
        initialize(expected, seed);
        initialize(fallback, seed);
        initialize(actual, seed);
        initialize(native, seed);
        std::array<std::byte, 8> expectedMemory{}, fallbackMemory{}, actualMemory{}, nativeMemory{};
        const auto a = replicated.execute(
            *prepared.compiled(), expectedMemory, expected, source.size());
        XECPreparedExecutionTelemetry fallbackTelemetry;
        const auto fb = engine.execute(
            regionFallback, fallbackMemory, fallback, source.size(), &fallbackTelemetry);
        XECPreparedExecutionTelemetry telemetry;
        const auto b = engine.execute(
            prepared, actualMemory, actual, source.size(), &telemetry);
        executeNativeReference(native, nativeMemory);
        const bool semanticMatch =
            sameState(expected, fallback, expectedMemory, fallbackMemory, liveOut) &&
            sameState(expected, actual, expectedMemory, actualMemory, liveOut) &&
            sameState(expected, native, expectedMemory, nativeMemory, liveOut);
        if (a.status != XECStatus::Halted || fb.status != XECStatus::Halted ||
            b.status != XECStatus::Halted ||
            native.status != static_cast<uint32_t>(XECStatus::Halted) ||
            !semanticMatch ||
            fallbackTelemetry.canonicalInstructions != 240 ||
            fallbackTelemetry.fallbackInstructions != 16 ||
            telemetry.canonicalInstructions != 240 ||
            telemetry.traceFastInstructions != 16 ||
            telemetry.fallbackInstructions != 0 ||
            telemetry.replicatedInstructions != 0 ||
            telemetry.dispatchlessInstructions != 0 ||
            telemetry.residentRegisterMask != 0x3U ||
            telemetry.residentFlushes != 1 ||
            telemetry.tier != XECPreparedExecutionTier::Hybrid) {
            std::cerr << "mixed trace semantic/coverage validation failed"
                      << " replicatedStatus=" << static_cast<uint32_t>(a.status)
                      << " fallbackStatus=" << static_cast<uint32_t>(fb.status)
                      << " preparedStatus=" << static_cast<uint32_t>(b.status)
                      << " nativeStatus=" << native.status
                      << " semanticMatch=" << (semanticMatch ? "true" : "false")
                      << " canonical=" << telemetry.canonicalInstructions
                      << " traceFast=" << telemetry.traceFastInstructions
                      << " fallback=" << telemetry.fallbackInstructions
                      << " residentMask=0x" << std::hex << telemetry.residentRegisterMask
                      << std::dec << " residentFlushes=" << telemetry.residentFlushes
                      << " regionFallback=" << fallbackTelemetry.fallbackInstructions
                      << '\n';
            return 4;
        }
        representativeTelemetry = telemetry;
        representativeFallbackTelemetry = fallbackTelemetry;
    }

    // Timed sections intentionally omit execution telemetry. The representative
    // runs above validate exact tier counts; production runtimes may sample
    // telemetry outside the hot path instead of paying counter writes per call.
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
            hash = mix(hash, checksumState(state, memory, liveOut) ^ execution);
        }
        return hash;
    });

    const auto regionFallbackTiming = benchmark(warmups, samples, [&](size_t sample) {
        uint64_t hash = kHashOffset;
        for (uint32_t execution = 0; execution < kExecutionsPerSample; ++execution) {
            const uint64_t seed = sample * kExecutionsPerSample + execution;
            XECMachineState state{};
            initialize(state, seed);
            std::array<std::byte, 8> memory{};
            const auto result = engine.execute(
                regionFallback, memory, state, source.size(), nullptr);
            if (result.status != XECStatus::Halted) std::abort();
            hash = mix(hash, checksumState(state, memory, liveOut) ^ execution);
        }
        return hash;
    });

    const auto preparedTiming = benchmark(warmups, samples, [&](size_t sample) {
        uint64_t hash = kHashOffset;
        for (uint32_t execution = 0; execution < kExecutionsPerSample; ++execution) {
            const uint64_t seed = sample * kExecutionsPerSample + execution;
            XECMachineState state{};
            initialize(state, seed);
            std::array<std::byte, 8> memory{};
            const auto result = engine.execute(
                prepared, memory, state, source.size(), nullptr);
            if (result.status != XECStatus::Halted) std::abort();
            hash = mix(hash, checksumState(state, memory, liveOut) ^ execution);
        }
        return hash;
    });

    const auto nativeTiming = benchmark(warmups, samples, [&](size_t sample) {
        uint64_t hash = kHashOffset;
        for (uint32_t execution = 0; execution < kExecutionsPerSample; ++execution) {
            const uint64_t seed = sample * kExecutionsPerSample + execution;
            XECMachineState state{};
            initialize(state, seed);
            std::array<std::byte, 8> memory{};
            executeNativeReference(state, memory);
            if (state.status != static_cast<uint32_t>(XECStatus::Halted)) std::abort();
            hash = mix(hash, checksumState(state, memory, liveOut) ^ execution);
        }
        return hash;
    });

    const bool checksumsValid = replicatedTiming.checksum == regionFallbackTiming.checksum &&
        replicatedTiming.checksum == preparedTiming.checksum &&
        replicatedTiming.checksum == nativeTiming.checksum;
    const double canonicalCoverage =
        100.0 * static_cast<double>(prepared.stats().canonicalCoveredOperations) /
        static_cast<double>(source.size());
    const double preparedCoverage = prepared.stats().preparedFastCoverage() * 100.0;
    uint64_t branchCount = 0;
    uint64_t memoryOperationCount = 0;
    for (const auto& instruction : source) {
        if (instruction.opcode == static_cast<uint32_t>(XIROpcode::BranchIf))
            ++branchCount;
        if (instruction.opcode == static_cast<uint32_t>(XIROpcode::Load64) ||
            instruction.opcode == static_cast<uint32_t>(XIROpcode::Store64))
            ++memoryOperationCount;
    }
    uint32_t canonicalLiveInMask = 0;
    uint32_t canonicalLiveOutMask = 0;
    for (const auto& region : prepared.compiled()->regions) {
        canonicalLiveInMask |= region.liveInRegisterMask;
        canonicalLiveOutMask |= region.liveOutRegisterMask;
    }
    const uint64_t runtimeFastOps =
        representativeTelemetry.canonicalInstructions +
        representativeTelemetry.traceFastInstructions +
        representativeTelemetry.dispatchlessInstructions +
        representativeTelemetry.replicatedInstructions;

    std::cout << "MosaicXEC mixed-emulator-trace sourceXIR=" << source.size()
              << " canonicalCovered=" << prepared.stats().canonicalCoveredOperations
              << " canonicalCoveragePercent=" << std::fixed << std::setprecision(2)
              << canonicalCoverage
              << " preparedFastCoveragePercent=" << preparedCoverage
              << " traceFastXIR=" << prepared.stats().traceFastInstructions
              << " preparedSegments=" << prepared.stats().preparedTraceSegments
              << " residentRegisterMask=0x" << std::hex
              << prepared.stats().traceResidentRegisterMask << std::dec
              << " exec/sample=" << kExecutionsPerSample
              << " warmups=" << warmups << " samples=" << samples << '\n';
    std::cout << "canonicalPlanCoveragePercent=" << coverage.aotCoverage() * 100.0
              << " repeatedMotifCoveragePercent=" << coverage.repeatedMotifCoverage() * 100.0
              << " sourceXIR=" << prepared.stats().sourceInstructions
              << " optimizedFastOps=" << prepared.stats().optimizedFastOperations
              << " elided=" << prepared.stats().elidedInstructions
              << " folded=" << prepared.stats().foldedInstructions
              << " runtimeFastOps=" << runtimeFastOps
              << " canonicalInstructions=" << representativeTelemetry.canonicalInstructions
              << " traceFastInstructions=" << representativeTelemetry.traceFastInstructions
              << " dispatchlessInstructions=" << representativeTelemetry.dispatchlessInstructions
              << " replicatedInstructions=" << representativeTelemetry.replicatedInstructions
              << " fallbackInstructions=" << representativeTelemetry.fallbackInstructions
              << " regionFallbackInstructions=" << representativeFallbackTelemetry.fallbackInstructions
              << " residentFlushes=" << representativeTelemetry.residentFlushes
              << " fallbackSegments=" << representativeTelemetry.fallbackSegments
              << " branchCount=" << branchCount
              << " memoryOperationCount=" << memoryOperationCount
              << " liveInMask=0x" << std::hex << canonicalLiveInMask
              << " liveOutMask=0x" << canonicalLiveOutMask << std::dec
              << " checksumValidation=" << (checksumsValid ? "true" : "false") << '\n';
    std::cout << "semanticCrossCheck=" << (checksumsValid ? "true" : "false")
              << " timedTelemetry=false"
              << " compiler=" << __VERSION__
              << " buildConfiguration=" << MOSAICXEC_BUILD_CONFIGURATION
              << " thinLTO=" << (MOSAICXEC_THINLTO ? "true" : "false")
              << " sourceCommit=" << MOSAICXEC_SOURCE_COMMIT << '\n';
    std::cout << std::left << std::setw(30) << "tier" << std::right
              << std::setw(12) << "min ns" << std::setw(12) << "p50 ns"
              << std::setw(12) << "p95 ns" << std::setw(12) << "p99 ns"
              << std::setw(12) << "max ns" << std::setw(18) << "M XIR/s" << '\n';
    print("replicated-8", "raw dynamic", replicatedTiming, source.size());
    print("hybrid region fallback", "raw dynamic", regionFallbackTiming, source.size());
    print("prepared trace-fast XEC", "raw dynamic", preparedTiming, source.size());
    print("native-AOT reference", "equivalent", nativeTiming, source.size());

    const double preparedSpeedup = preparedTiming.timing.p50 == 0.0
        ? 0.0 : regionFallbackTiming.timing.p50 / preparedTiming.timing.p50;
    const double nativeFraction = preparedTiming.timing.p50 == 0.0
        ? 0.0 : nativeTiming.timing.p50 / preparedTiming.timing.p50;
    std::cout << "replicatedChecksum=" << replicatedTiming.checksum
              << " regionFallbackChecksum=" << regionFallbackTiming.checksum
              << " preparedChecksum=" << preparedTiming.checksum
              << " nativeChecksum=" << nativeTiming.checksum
              << " traceFastSpeedupVsRegionFallback=" << preparedSpeedup
              << " preparedLatencyOverNative="
              << (nativeTiming.timing.p50 == 0.0 ? 0.0 :
                  preparedTiming.timing.p50 / nativeTiming.timing.p50)
              << " preparedThroughputFractionOfNative=" << nativeFraction
              << " valid=" << (checksumsValid ? "true" : "false") << '\n';

    std::cout << "{\"benchmark\":\"mixed-emulator-trace\",\"sourceXIR\":"
              << prepared.stats().sourceInstructions
              << ",\"optimizedFastOps\":" << prepared.stats().optimizedFastOperations
              << ",\"elided\":" << prepared.stats().elidedInstructions
              << ",\"folded\":" << prepared.stats().foldedInstructions
              << ",\"canonicalCoveredOperations\":"
              << prepared.stats().canonicalCoveredOperations
              << ",\"traceFastPreparedOperations\":" << prepared.stats().traceFastInstructions
              << ",\"preparedTraceSegments\":" << prepared.stats().preparedTraceSegments
              << ",\"traceResidentRegisterMask\":"
              << prepared.stats().traceResidentRegisterMask
              << ",\"canonicalInstructionCount\":"
              << representativeTelemetry.canonicalInstructions
              << ",\"traceFastInstructionCount\":"
              << representativeTelemetry.traceFastInstructions
              << ",\"dispatchlessInstructionCount\":"
              << representativeTelemetry.dispatchlessInstructions
              << ",\"replicatedInstructionCount\":"
              << representativeTelemetry.replicatedInstructions
              << ",\"fallbackInstructionCount\":"
              << representativeTelemetry.fallbackInstructions
              << ",\"residentFlushes\":" << representativeTelemetry.residentFlushes
              << ",\"branchCount\":" << branchCount
              << ",\"memoryOperationCount\":" << memoryOperationCount
              << ",\"runtimeFastOps\":" << runtimeFastOps
              << ",\"fallbackSegments\":" << representativeTelemetry.fallbackSegments
              << ",\"liveInMask\":" << canonicalLiveInMask
              << ",\"liveOutMask\":" << canonicalLiveOutMask
              << ",\"timedTelemetry\":false"
              << ",\"traceFastSpeedupVsRegionFallback\":" << preparedSpeedup
              << ",\"preparedThroughputFractionOfNative\":" << nativeFraction
              << ",\"timing\":["
              << "{\"tier\":\"replicated-8\",\"classification\":\"raw dynamic\",\"minNs\":"
              << replicatedTiming.timing.min << ",\"p50Ns\":" << replicatedTiming.timing.p50
              << ",\"p95Ns\":" << replicatedTiming.timing.p95 << ",\"p99Ns\":"
              << replicatedTiming.timing.p99 << ",\"maxNs\":" << replicatedTiming.timing.max
              << ",\"throughputMXIRs\":" << throughputFor(replicatedTiming, source.size()) << "},"
              << "{\"tier\":\"hybrid region fallback\",\"classification\":\"raw dynamic\",\"minNs\":"
              << regionFallbackTiming.timing.min << ",\"p50Ns\":" << regionFallbackTiming.timing.p50
              << ",\"p95Ns\":" << regionFallbackTiming.timing.p95 << ",\"p99Ns\":"
              << regionFallbackTiming.timing.p99 << ",\"maxNs\":" << regionFallbackTiming.timing.max
              << ",\"throughputMXIRs\":" << throughputFor(regionFallbackTiming, source.size()) << "},"
              << "{\"tier\":\"prepared trace-fast XEC\",\"classification\":\"raw dynamic\",\"minNs\":"
              << preparedTiming.timing.min << ",\"p50Ns\":" << preparedTiming.timing.p50
              << ",\"p95Ns\":" << preparedTiming.timing.p95 << ",\"p99Ns\":"
              << preparedTiming.timing.p99 << ",\"maxNs\":" << preparedTiming.timing.max
              << ",\"throughputMXIRs\":" << throughputFor(preparedTiming, source.size()) << "},"
              << "{\"tier\":\"native-AOT reference\",\"classification\":\"equivalent\",\"minNs\":"
              << nativeTiming.timing.min << ",\"p50Ns\":" << nativeTiming.timing.p50
              << ",\"p95Ns\":" << nativeTiming.timing.p95 << ",\"p99Ns\":"
              << nativeTiming.timing.p99 << ",\"maxNs\":" << nativeTiming.timing.max
              << ",\"throughputMXIRs\":" << throughputFor(nativeTiming, source.size()) << "}]"
              << ",\"checksumValidation\":" << (checksumsValid ? "true" : "false")
              << ",\"semanticCrossCheck\":" << (checksumsValid ? "true" : "false")
              << ",\"valid\":" << (checksumsValid ? "true" : "false")
              << ",\"sourceCommit\":\""
#ifdef MOSAICXEC_SOURCE_COMMIT
              << MOSAICXEC_SOURCE_COMMIT
#else
              << "unknown"
#endif
              << "\"}\n";
    return checksumsValid ? 0 : 5;
}
