/* MosaicXEC packed-pair NEON benchmark. SPDX-License-Identifier: AGPL-3.0-only */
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
#include <mosaic/exec/XECSIMDExecutor.h>
#include <mosaic/exec/XECVectorBackend.h>
#include <mosaic/exec/XECVectorState.h>

namespace {
using Clock = std::chrono::steady_clock;
using namespace mosaic::exec;

volatile uint64_t gSink = 0;
constexpr uint32_t kResidentExecutionsPerSample = 64;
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
struct StrictState { uint64_t r0 = 0; uint64_t r1 = 0; };
struct PairState { StrictState lane0; StrictState lane1; };

[[nodiscard]] uint64_t mixChecksum(uint64_t hash, uint64_t value) noexcept {
    value ^= value >> 33U;
    value *= 0xff51afd7ed558ccdULL;
    value ^= value >> 33U;
    return (hash ^ value) * kHashPrime;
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

[[nodiscard]] PairState initialPair(uint64_t seed) noexcept {
    return {
        .lane0 = {3 + seed, 5 + seed * 17U},
        .lane1 = {0x10003U + seed, 0x20005U + seed * 19U},
    };
}

void restartReference(PairState& state, uint32_t iteration) noexcept {
    state.lane0.r0 ^= 0x9e3779b97f4a7c15ULL + iteration;
    state.lane0.r1 += 0x100000001b3ULL + iteration;
    state.lane1.r0 ^= 0xc2b2ae3d27d4eb4fULL + iteration;
    state.lane1.r1 += 0x165667b19e3779f9ULL + iteration;
}

[[nodiscard]] uint64_t pairChecksum(const PairState& state, uint64_t tag = 0) noexcept {
    uint64_t hash = mixChecksum(kHashOffset, state.lane0.r0);
    hash = mixChecksum(hash, state.lane0.r1);
    hash = mixChecksum(hash, state.lane1.r0);
    hash = mixChecksum(hash, state.lane1.r1);
    return mixChecksum(hash, tag);
}

XIRInstruction op(XIROpcode code, uint32_t d = 0, uint32_t a = 0, uint32_t b = 0) {
    return {static_cast<uint32_t>(code), d, a, b, 0};
}

std::vector<XIRInstruction> makeSerialChain() {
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
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (end == text || *end || value == 0 || value > std::numeric_limits<size_t>::max())
        return fallback;
    return static_cast<size_t>(value);
}

uint64_t elapsed(Clock::time_point start, Clock::time_point end) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
}

Distribution summarize(std::vector<uint64_t> values, uint32_t divisor = 1) {
    std::sort(values.begin(), values.end());
    const auto percentile = [&](double p) {
        const double position = p * static_cast<double>(values.size() - 1);
        const size_t low = static_cast<size_t>(position);
        const size_t high = std::min(low + 1, values.size() - 1);
        const double fraction = position - static_cast<double>(low);
        const double total = static_cast<double>(values[low]) * (1.0 - fraction) +
                             static_cast<double>(values[high]) * fraction;
        return total / static_cast<double>(divisor);
    };
    return {
        .minimum = static_cast<double>(values.front()) / divisor,
        .p50 = percentile(.50), .p95 = percentile(.95), .p99 = percentile(.99),
        .maximum = static_cast<double>(values.back()) / divisor,
    };
}

template <typename Run>
BenchmarkResult benchmark(size_t warmups, size_t samples, Run&& run,
                          uint32_t timedExecutions = 1) {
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
    return {.timing = summarize(std::move(timings), timedExecutions), .checksum = checksum};
}

template <typename Prepare, typename Run>
BenchmarkResult benchmarkPrepared(size_t warmups, size_t samples,
                                  Prepare&& prepare, Run&& run,
                                  uint32_t timedExecutions) {
    std::vector<uint64_t> timings;
    timings.reserve(samples);
    for (size_t i = 0; i < warmups; ++i) {
        prepare(i);
        gSink = mixChecksum(gSink, run() ^ static_cast<uint64_t>(i));
    }

    uint64_t checksum = kHashOffset;
    for (size_t i = 0; i < samples; ++i) {
        prepare(i + warmups);  // Explicitly outside the timed section.
        const auto start = Clock::now();
        const uint64_t sampleChecksum = run();
        const auto end = Clock::now();
        checksum = mixChecksum(checksum, sampleChecksum ^ static_cast<uint64_t>(i));
        gSink = mixChecksum(gSink, sampleChecksum + static_cast<uint64_t>(i));
        timings.push_back(elapsed(start, end));
    }
    return {.timing = summarize(std::move(timings), timedExecutions), .checksum = checksum};
}

void print(const char* name, const BenchmarkResult& result,
           uint64_t rawXIRPerExecution, uint32_t timedExecutions = 1) {
    const Distribution& d = result.timing;
    const double throughput = d.p50 == 0.0
        ? 0.0 : static_cast<double>(rawXIRPerExecution) * 1000.0 / d.p50;
    std::cout << std::left << std::setw(34) << name
              << std::right << std::setw(10) << timedExecutions
              << std::setw(12) << std::fixed << std::setprecision(2) << d.minimum
              << std::setw(12) << d.p50 << std::setw(12) << d.p95
              << std::setw(12) << d.p99 << std::setw(12) << d.maximum
              << std::setw(18) << std::setprecision(1) << throughput << '\n';
}

void initializePacked(XECVectorMachineState2& state, uint64_t seed) {
    state = {};
    const PairState initial = initialPair(seed);
    state.registers[0][0] = initial.lane0.r0;
    state.registers[1][0] = initial.lane0.r1;
    state.registers[0][1] = initial.lane1.r0;
    state.registers[1][1] = initial.lane1.r1;
}

void restartPacked(XECVectorMachineState2& state, uint32_t iteration) {
    state.registers[0][0] ^= 0x9e3779b97f4a7c15ULL + iteration;
    state.registers[1][0] += 0x100000001b3ULL + iteration;
    state.registers[0][1] ^= 0xc2b2ae3d27d4eb4fULL + iteration;
    state.registers[1][1] += 0x165667b19e3779f9ULL + iteration;
    for (uint32_t lane = 0; lane < kXECVectorStateLanes2; ++lane) {
        state.programCounter[lane] = 0;
        state.steps[lane] = 0;
        state.predicate[lane] = 0;
        state.status[lane] = static_cast<uint32_t>(XECStatus::Running);
    }
}

[[nodiscard]] PairState livePair(const XECVectorMachineState2& state) noexcept {
    return {
        .lane0 = {state.registers[0][0], state.registers[1][0]},
        .lane1 = {state.registers[0][1], state.registers[1][1]},
    };
}

[[nodiscard]] uint64_t referenceSingleSample(size_t sample) noexcept {
    PairState state = initialPair(sample);
    state.lane0 = executeReferenceStrict(state.lane0);
    state.lane1 = executeReferenceStrict(state.lane1);
    return pairChecksum(state);
}

[[nodiscard]] uint64_t referenceResidentSample(size_t sample) noexcept {
    PairState state = initialPair(sample * kResidentExecutionsPerSample);
    uint64_t checksum = kHashOffset;
    for (uint32_t iteration = 0; iteration < kResidentExecutionsPerSample; ++iteration) {
        if (iteration != 0) restartReference(state, iteration);
        state.lane0 = executeReferenceStrict(state.lane0);
        state.lane1 = executeReferenceStrict(state.lane1);
        checksum = mixChecksum(checksum, pairChecksum(state, iteration));
    }
    return checksum;
}

[[nodiscard]] uint64_t expectedChecksum(size_t warmups, size_t samples, bool resident) noexcept {
    uint64_t checksum = kHashOffset;
    for (size_t i = 0; i < samples; ++i) {
        const size_t sample = i + warmups;
        const uint64_t sampleChecksum = resident
            ? referenceResidentSample(sample) : referenceSingleSample(sample);
        checksum = mixChecksum(checksum, sampleChecksum ^ static_cast<uint64_t>(i));
    }
    return checksum;
}

[[nodiscard]] bool samePair(const PairState& a, const PairState& b) noexcept {
    return a.lane0.r0 == b.lane0.r0 && a.lane0.r1 == b.lane0.r1 &&
           a.lane1.r0 == b.lane1.r0 && a.lane1.r1 == b.lane1.r1;
}

}  // namespace

int main(int argc, char** argv) {
    const size_t samples = argc > 1 ? parseCount(argv[1], 5000) : 5000;
    const size_t warmups = argc > 2 ? parseCount(argv[2], 500) : 500;
    const auto program = makeSerialChain();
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
        std::cerr << "packed-pair benchmark is not a strict dynamic workload\n"; return 2;
    }

    XECCanonicalKernelPlan canonical;
    XECCanonicalAOTPlan canonicalAOT;
    if (!buildXECCanonicalKernelPlan(*compiled, canonical, diagnostic) ||
        !buildXECCanonicalAOTPlan(*compiled, canonical, canonicalAOT, diagnostic)) {
        std::cerr << diagnostic << '\n'; return 3;
    }
    if (canonicalAOT.enabledRegions != 1 || canonicalAOT.coveredOperations != program.size() ||
        canonicalAOT.regions[0].kind != XECCanonicalAOTKernelKind::Recurrence8) {
        std::cerr << "strict recurrence is not fully covered by canonical AOT kernel\n"; return 4;
    }

    const auto capabilities = xecVectorCapabilities();
    if (capabilities.backend != XECVectorBackend::NEON128 || capabilities.lanes64 != 2) {
        std::cerr << "packed-pair benchmark requires active NEON128 x2 backend\n"; return 5;
    }

    std::array<std::byte, 1> memory{};
    XECReplicatedCPUExecutor replicated;
    XECSIMDCPUExecutor simd;
    XECCanonicalAOTCPUExecutor canonicalExecutor;

    // Independent semantic/backend validation before timing.
    for (uint64_t seed : {0ULL, 1ULL, 0x123456789ULL, 0xfedcba987ULL}) {
        PairState expected = initialPair(seed);
        expected.lane0 = executeReferenceStrict(expected.lane0);
        expected.lane1 = executeReferenceStrict(expected.lane1);

        XECMachineState first{};
        XECMachineState second{};
        const PairState initial = initialPair(seed);
        first.registers[0] = initial.lane0.r0; first.registers[1] = initial.lane0.r1;
        second.registers[0] = initial.lane1.r0; second.registers[1] = initial.lane1.r1;
        const auto pairResult = simd.executePair(*compiled, memory, first, second, program.size());
        const PairState convenienceActual{{first.registers[0], first.registers[1]},
                                          {second.registers[0], second.registers[1]}};
        if (!samePair(expected, convenienceActual) ||
            pairResult.backend != XECVectorBackend::NEON128 ||
            pairResult.vectorizedInstructionsPerContext != program.size()) {
            std::cerr << "NEON convenience semantic/backend validation failed\n"; return 6;
        }

        XECVectorMachineState2 packed{};
        initializePacked(packed, seed);
        const auto packedResult = simd.executePackedPair(*compiled, memory, packed, program.size());
        if (!samePair(expected, livePair(packed)) ||
            packedResult.backend != XECVectorBackend::NEON128 ||
            packedResult.vectorizedInstructionsPerContext != program.size()) {
            std::cerr << "persistent SoA semantic/backend validation failed\n"; return 7;
        }

        initializePacked(packed, seed);
        const auto canonicalResult = canonicalExecutor.executePackedPair(
            *compiled, canonical, canonicalAOT, memory, packed, program.size());
        if (!samePair(expected, livePair(packed)) ||
            canonicalResult.backend != XECVectorBackend::NEON128 ||
            canonicalResult.kernelCoveredInstructionsPerContext != program.size()) {
            std::cerr << "canonical AOT NEON semantic/backend validation failed\n"; return 8;
        }
    }

    const auto scalarTwoContexts = benchmark(warmups, samples, [&](size_t i) {
        const PairState initial = initialPair(i);
        XECMachineState first{};
        first.registers[0] = initial.lane0.r0; first.registers[1] = initial.lane0.r1;
        XECMachineState second{};
        second.registers[0] = initial.lane1.r0; second.registers[1] = initial.lane1.r1;
        const auto a = replicated.execute(*compiled, memory, first, program.size());
        const auto b = replicated.execute(*compiled, memory, second, program.size());
        if (a.status != XECStatus::BudgetExhausted || b.status != XECStatus::BudgetExhausted)
            std::abort();
        return pairChecksum({{first.registers[0], first.registers[1]},
                             {second.registers[0], second.registers[1]}});
    });

    const auto conveniencePair = benchmark(warmups, samples, [&](size_t i) {
        const PairState initial = initialPair(i);
        XECMachineState first{};
        first.registers[0] = initial.lane0.r0; first.registers[1] = initial.lane0.r1;
        XECMachineState second{};
        second.registers[0] = initial.lane1.r0; second.registers[1] = initial.lane1.r1;
        const auto result = simd.executePair(*compiled, memory, first, second, program.size());
        if (result.first.status != XECStatus::BudgetExhausted ||
            result.second.status != XECStatus::BudgetExhausted ||
            result.backend != XECVectorBackend::NEON128 ||
            result.vectorizedInstructionsPerContext != program.size()) std::abort();
        return pairChecksum({{first.registers[0], first.registers[1]},
                             {second.registers[0], second.registers[1]}});
    });

    const auto persistentPacked = benchmark(warmups, samples, [&](size_t i) {
        XECVectorMachineState2 state{};
        initializePacked(state, i);
        const auto result = simd.executePackedPair(*compiled, memory, state, program.size());
        if (result.status[0] != XECStatus::BudgetExhausted ||
            result.status[1] != XECStatus::BudgetExhausted ||
            result.backend != XECVectorBackend::NEON128 ||
            result.vectorizedInstructionsPerContext != program.size()) std::abort();
        return pairChecksum(livePair(state));
    });

    const auto canonicalPacked = benchmark(warmups, samples, [&](size_t i) {
        XECVectorMachineState2 state{};
        initializePacked(state, i);
        const auto result = canonicalExecutor.executePackedPair(
            *compiled, canonical, canonicalAOT, memory, state, program.size());
        if (result.status[0] != XECStatus::BudgetExhausted ||
            result.status[1] != XECStatus::BudgetExhausted ||
            result.backend != XECVectorBackend::NEON128 ||
            result.kernelCoveredInstructionsPerContext != program.size()) std::abort();
        return pairChecksum(livePair(state));
    });

    XECVectorMachineState2 residentState{};
    size_t residentSample = 0;
    const auto residentPacked = benchmarkPrepared(
        warmups, samples,
        [&](size_t sample) {
            residentSample = sample;
            initializePacked(residentState, sample * kResidentExecutionsPerSample);
        },
        [&]() {
            uint64_t checksum = kHashOffset;
            for (uint32_t iteration = 0; iteration < kResidentExecutionsPerSample; ++iteration) {
                if (iteration != 0) restartPacked(residentState, iteration);
                const auto result = simd.executePackedPair(
                    *compiled, memory, residentState, program.size());
                if (result.status[0] != XECStatus::BudgetExhausted ||
                    result.status[1] != XECStatus::BudgetExhausted ||
                    result.backend != XECVectorBackend::NEON128 ||
                    result.vectorizedInstructionsPerContext != program.size()) std::abort();
                checksum = mixChecksum(checksum, pairChecksum(livePair(residentState), iteration));
            }
            gSink = mixChecksum(gSink, residentSample);
            return checksum;
        }, kResidentExecutionsPerSample);

    XECVectorMachineState2 residentCanonicalState{};
    size_t residentCanonicalSample = 0;
    const auto residentCanonical = benchmarkPrepared(
        warmups, samples,
        [&](size_t sample) {
            residentCanonicalSample = sample;
            initializePacked(residentCanonicalState, sample * kResidentExecutionsPerSample);
        },
        [&]() {
            uint64_t checksum = kHashOffset;
            for (uint32_t iteration = 0; iteration < kResidentExecutionsPerSample; ++iteration) {
                if (iteration != 0) restartPacked(residentCanonicalState, iteration);
                const auto result = canonicalExecutor.executePackedPair(
                    *compiled, canonical, canonicalAOT, memory,
                    residentCanonicalState, program.size());
                if (result.status[0] != XECStatus::BudgetExhausted ||
                    result.status[1] != XECStatus::BudgetExhausted ||
                    result.backend != XECVectorBackend::NEON128 ||
                    result.kernelCoveredInstructionsPerContext != program.size()) std::abort();
                checksum = mixChecksum(
                    checksum, pairChecksum(livePair(residentCanonicalState), iteration));
            }
            gSink = mixChecksum(gSink, residentCanonicalSample);
            return checksum;
        }, kResidentExecutionsPerSample);

    const uint64_t expectedSingle = expectedChecksum(warmups, samples, false);
    const uint64_t expectedResident = expectedChecksum(warmups, samples, true);
    const bool checksumValid =
        scalarTwoContexts.checksum == expectedSingle &&
        conveniencePair.checksum == expectedSingle &&
        persistentPacked.checksum == expectedSingle &&
        canonicalPacked.checksum == expectedSingle &&
        residentPacked.checksum == expectedResident &&
        residentCanonical.checksum == expectedResident;
    if (!checksumValid) {
        std::cerr << "packed-pair measured checksum validation failed\n"; return 9;
    }

    constexpr uint64_t aggregateXIR = 256U * 2U;
    std::cout << "MosaicXEC strict packed-pair benchmark"
              << " sourceXIR/context=" << program.size()
              << " aggregateXIR/execution=" << aggregateXIR
              << " canonicalKernel=Recurrence8 repetitions=" << canonicalAOT.regions[0].repetitionCount
              << " coveredOps=" << canonicalAOT.coveredOperations
              << " warmups=" << warmups << " samples=" << samples << '\n';
    std::cout << "fastOps=" << compiled->fastOperations.size()
              << " elided=" << compiled->elidedInstructionCount
              << " folded=" << compiled->foldedInstructionCount << '\n';
    std::cout << "validation semanticCrossCheck=true checksumValidation=true"
              << " backend=NEON128 lanes64=2 fallbackCount=0 valid=true"
              << " residentInitialSetupTimed=false residentRestartTimed=true\n";
    std::cout << std::left << std::setw(34) << "tier"
              << std::right << std::setw(10) << "exec/sample" << std::setw(12) << "min ns"
              << std::setw(12) << "p50 ns" << std::setw(12) << "p95 ns"
              << std::setw(12) << "p99 ns" << std::setw(12) << "max ns"
              << std::setw(18) << "M raw XIR/s agg" << '\n';
    print("scalar replicated x2", scalarTwoContexts, aggregateXIR);
    print("NEON convenience x2", conveniencePair, aggregateXIR);
    print("NEON persistent SoA x2", persistentPacked, aggregateXIR);
    print("canonical AOT NEON x2", canonicalPacked, aggregateXIR);
    print("resident SoA NEON x2", residentPacked, aggregateXIR, kResidentExecutionsPerSample);
    print("resident canonical AOT x2", residentCanonical, aggregateXIR, kResidentExecutionsPerSample);
    std::cout << "nonresidentChecksum=" << expectedSingle
              << " residentChecksum=" << expectedResident
              << " sink=" << gSink << '\n';
    return 0;
}
