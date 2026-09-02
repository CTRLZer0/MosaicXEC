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
#include <mosaic/exec/XECVectorState.h>

namespace {
using Clock = std::chrono::steady_clock;
using namespace mosaic::exec;

volatile uint64_t gChecksum = 0;
constexpr uint32_t kResidentExecutionsPerSample = 64;

struct Distribution {
    double minimum = 0;
    double p50 = 0;
    double p95 = 0;
    double p99 = 0;
    double maximum = 0;
};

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
Distribution benchmark(size_t warmups, size_t samples, Run&& run,
                       uint32_t timedExecutions = 1) {
    std::vector<uint64_t> timings;
    timings.reserve(samples);
    for (size_t i = 0; i < warmups; ++i) gChecksum ^= run(i);
    for (size_t i = 0; i < samples; ++i) {
        const auto start = Clock::now();
        const uint64_t checksum = run(i + warmups);
        const auto end = Clock::now();
        gChecksum ^= checksum;
        timings.push_back(elapsed(start, end));
    }
    return summarize(std::move(timings), timedExecutions);
}

void print(const char* name, const Distribution& d, uint64_t rawXIRPerExecution,
           uint32_t timedExecutions = 1) {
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
    state.registers[0][0] = 3 + seed;
    state.registers[1][0] = 5 + seed * 17U;
    state.registers[0][1] = 0x10003U + seed;
    state.registers[1][1] = 0x20005U + seed * 19U;
}

void restartPacked(XECVectorMachineState2& state, uint32_t iteration) {
    // Keep the previous outputs as the next inputs but perturb both lanes so the
    // repeated hot-region benchmark cannot converge to a reusable constant state.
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

uint64_t packedChecksum(const XECVectorMachineState2& state) {
    return state.registers[0][0] ^ state.registers[1][0] ^
           state.registers[0][1] ^ state.registers[1][1];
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
    if (canonicalAOT.enabledRegions != 1 || canonicalAOT.coveredOperations != program.size()) {
        std::cerr << "strict recurrence is not fully covered by canonical AOT kernel\n"; return 4;
    }

    std::array<std::byte, 1> memory{};
    XECReplicatedCPUExecutor replicated;
    XECSIMDCPUExecutor simd;
    XECCanonicalAOTCPUExecutor canonicalExecutor;

    const auto scalarTwoContexts = benchmark(warmups, samples, [&](size_t i) {
        XECMachineState first{}; first.registers[0] = 3 + i; first.registers[1] = 5 + i * 17U;
        XECMachineState second{}; second.registers[0] = 0x10003U + i; second.registers[1] = 0x20005U + i * 19U;
        const auto a = replicated.execute(*compiled, memory, first, program.size());
        const auto b = replicated.execute(*compiled, memory, second, program.size());
        if (a.status != XECStatus::BudgetExhausted || b.status != XECStatus::BudgetExhausted) std::abort();
        return first.registers[0] ^ first.registers[1] ^ second.registers[0] ^ second.registers[1];
    });

    const auto conveniencePair = benchmark(warmups, samples, [&](size_t i) {
        XECMachineState first{}; first.registers[0] = 3 + i; first.registers[1] = 5 + i * 17U;
        XECMachineState second{}; second.registers[0] = 0x10003U + i; second.registers[1] = 0x20005U + i * 19U;
        const auto result = simd.executePair(*compiled, memory, first, second, program.size());
        if (result.first.status != XECStatus::BudgetExhausted || result.second.status != XECStatus::BudgetExhausted) std::abort();
        return first.registers[0] ^ first.registers[1] ^ second.registers[0] ^ second.registers[1];
    });

    const auto persistentPacked = benchmark(warmups, samples, [&](size_t i) {
        XECVectorMachineState2 state{}; initializePacked(state, i);
        const auto result = simd.executePackedPair(*compiled, memory, state, program.size());
        if (result.status[0] != XECStatus::BudgetExhausted || result.status[1] != XECStatus::BudgetExhausted) std::abort();
        return packedChecksum(state);
    });

    const auto canonicalPacked = benchmark(warmups, samples, [&](size_t i) {
        XECVectorMachineState2 state{}; initializePacked(state, i);
        const auto result = canonicalExecutor.executePackedPair(
            *compiled, canonical, canonicalAOT, memory, state, program.size());
        if (result.status[0] != XECStatus::BudgetExhausted || result.status[1] != XECStatus::BudgetExhausted ||
            result.kernelCoveredInstructionsPerContext != program.size()) std::abort();
        return packedChecksum(state);
    });

    const auto residentPacked = benchmark(warmups, samples, [&](size_t sample) {
        XECVectorMachineState2 state{}; initializePacked(state, sample * kResidentExecutionsPerSample);
        uint64_t checksum = 0;
        for (uint32_t iteration = 0; iteration < kResidentExecutionsPerSample; ++iteration) {
            if (iteration != 0) restartPacked(state, iteration);
            const auto result = simd.executePackedPair(*compiled, memory, state, program.size());
            if (result.status[0] != XECStatus::BudgetExhausted || result.status[1] != XECStatus::BudgetExhausted) std::abort();
            checksum ^= packedChecksum(state) + iteration;
        }
        return checksum;
    }, kResidentExecutionsPerSample);

    const auto residentCanonical = benchmark(warmups, samples, [&](size_t sample) {
        XECVectorMachineState2 state{}; initializePacked(state, sample * kResidentExecutionsPerSample);
        uint64_t checksum = 0;
        for (uint32_t iteration = 0; iteration < kResidentExecutionsPerSample; ++iteration) {
            if (iteration != 0) restartPacked(state, iteration);
            const auto result = canonicalExecutor.executePackedPair(
                *compiled, canonical, canonicalAOT, memory, state, program.size());
            if (result.status[0] != XECStatus::BudgetExhausted || result.status[1] != XECStatus::BudgetExhausted ||
                result.kernelCoveredInstructionsPerContext != program.size()) std::abort();
            checksum ^= packedChecksum(state) + iteration;
        }
        return checksum;
    }, kResidentExecutionsPerSample);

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
    std::cout << "checksum=" << gChecksum << '\n';
    return 0;
}
