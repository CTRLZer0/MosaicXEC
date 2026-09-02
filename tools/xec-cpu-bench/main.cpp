/* MosaicXEC CPU billion-XIR benchmark. SPDX-License-Identifier: AGPL-3.0-only */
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
#include <mosaic/exec/XECRegionResultCache.h>
#include <mosaic/exec/XECReplicatedExecutor.h>
#include <mosaic/exec/XECStaticStencil.h>

namespace {
using Clock = std::chrono::steady_clock;
using namespace mosaic::exec;

struct Distribution { double p50 = 0, p95 = 0, p99 = 0; };

XIRInstruction op(XIROpcode code, uint32_t d = 0, uint32_t a = 0,
                  uint32_t b = 0, uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), d, a, b, imm};
}

uint64_t elapsed(Clock::time_point a, Clock::time_point b) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
}

Distribution summarize(std::vector<uint64_t> values) {
    if (values.empty()) return {};
    std::sort(values.begin(), values.end());
    const auto percentile = [&](double p) {
        const double pos = p * static_cast<double>(values.size() - 1);
        const size_t low = static_cast<size_t>(pos);
        const size_t high = std::min(low + 1, values.size() - 1);
        const double fraction = pos - static_cast<double>(low);
        return static_cast<double>(values[low]) * (1.0 - fraction) +
               static_cast<double>(values[high]) * fraction;
    };
    return {percentile(.50), percentile(.95), percentile(.99)};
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

void print(const char* label, const Distribution& timing,
           uint64_t equivalentInstructions) {
    const double millionPerSecond = timing.p50 == 0.0
        ? 0.0
        : static_cast<double>(equivalentInstructions) * 1000.0 / timing.p50;
    std::cout << std::left << std::setw(22) << label
              << std::right << std::setw(12) << std::fixed << std::setprecision(1)
              << timing.p50 << std::setw(12) << timing.p95 << std::setw(12)
              << timing.p99 << std::setw(16) << std::setprecision(1)
              << millionPerSecond << '\n';
}

std::vector<XIRInstruction> makeDynamicChain() {
    std::vector<XIRInstruction> program;
    program.reserve(256);
    for (size_t i = 0; i < 32; ++i) {
        // Both r0 and r1 feed the next iteration. The 256-XIR chain therefore
        // cannot be reduced to one repeated independent iteration.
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

template <typename Run>
Distribution benchmark(size_t warmups, size_t samples, Run&& run) {
    std::vector<uint64_t> timings;
    timings.reserve(samples);
    for (size_t i = 0; i < warmups; ++i) run(i, false);
    for (size_t i = 0; i < samples; ++i) {
        const auto start = Clock::now();
        run(i, true);
        timings.push_back(elapsed(start, Clock::now()));
    }
    return summarize(std::move(timings));
}

}  // namespace

int main(int argc, char** argv) {
    using namespace mosaic::exec;
    const size_t samples = argc > 1 ? parseCount(argv[1], 1000) : 1000;
    const size_t warmups = argc > 2 ? parseCount(argv[2], 100) : 100;

    const auto program = makeDynamicChain();
    constexpr uint32_t liveOut = (uint32_t{1} << 0) | (uint32_t{1} << 1);

    XECExecutionPlanCache plans;
    std::shared_ptr<const XECCompiledProgram> compiled;
    std::string diagnostic;
    bool cacheHit = false;
    const auto compileStart = Clock::now();
    if (!plans.getOrCompile(
            program, compiled, cacheHit, diagnostic,
            {.boundaryLiveRegisterMask = liveOut})) {
        std::cerr << diagnostic << '\n';
        return 1;
    }
    const uint64_t coldPlanNs = elapsed(compileStart, Clock::now());

    std::shared_ptr<const XECCompiledProgram> warmPlan;
    const auto warmStart = Clock::now();
    if (!plans.getOrCompile(
            program, warmPlan, cacheHit, diagnostic,
            {.boundaryLiveRegisterMask = liveOut}) || !cacheHit) {
        std::cerr << "optimized execution plan cache failed warm lookup\n";
        return 2;
    }
    const uint64_t warmPlanNs = elapsed(warmStart, Clock::now());

    if (!compiled || compiled->regions.size() != 1 ||
        compiled->regions[0].liveInRegisterMask != liveOut ||
        compiled->regions[0].liveOutRegisterMask != liveOut) {
        std::cerr << "dynamic benchmark did not produce expected two-register live contract\n";
        return 3;
    }

    XECStaticStencilPlan stencilPlan;
    const auto stencilPlanStart = Clock::now();
    if (!buildXECStaticStencilPlan(*compiled, stencilPlan, diagnostic)) {
        std::cerr << diagnostic << '\n';
        return 4;
    }
    const uint64_t stencilPlanNs = elapsed(stencilPlanStart, Clock::now());
    if (stencilPlan.regions.size() != 1 || !stencilPlan.regions[0].enabled ||
        stencilPlan.coveredXIRInstructions != program.size()) {
        std::cerr << "dynamic benchmark was not fully covered by static ALU stencils\n";
        return 5;
    }

    XECCPUExecutor executor;
    XECReplicatedCPUExecutor replicatedExecutor;
    XECStaticStencilExecutor stencilExecutor;
    std::array<std::byte, 1> memory{};

    const auto baseline = benchmark(warmups, samples, [&](size_t, bool) {
        XECMachineState state{};
        state.registers[0] = 3;
        state.registers[1] = 5;
        const auto result = executor.execute(*compiled, memory, state, program.size());
        if (result.status != XECStatus::BudgetExhausted) std::abort();
    });

    const auto replicated = benchmark(warmups, samples, [&](size_t, bool) {
        XECMachineState state{};
        state.registers[0] = 3;
        state.registers[1] = 5;
        const auto result = replicatedExecutor.execute(
            *compiled, memory, state, program.size());
        if (result.status != XECStatus::BudgetExhausted) std::abort();
    });

    const auto staticStencil = benchmark(warmups, samples, [&](size_t, bool) {
        XECMachineState state{};
        state.registers[0] = 3;
        state.registers[1] = 5;
        const auto result = stencilExecutor.execute(
            *compiled, stencilPlan, memory, state, program.size());
        if (result.status != XECStatus::BudgetExhausted) std::abort();
    });

    XECRegionResultCache hotResults({
        .capacity = 64,
        .minimumRegionInstructions = 8,
        .maximumLiveInRegisters = 2,
        .maximumLiveOutRegisters = 2,
    });
    // Seed through the stencil path. Timed memo-hit samples then measure only
    // exact guard/fingerprint + live-out application + region bookkeeping.
    {
        XECMachineState seed{};
        seed.registers[0] = 3;
        seed.registers[1] = 5;
        const auto result = stencilExecutor.execute(
            *compiled, stencilPlan, memory, seed, program.size(), &hotResults);
        if (result.status != XECStatus::BudgetExhausted) std::abort();
    }
    const auto memoHit = benchmark(warmups, samples, [&](size_t, bool) {
        XECMachineState state{};
        state.registers[0] = 3;
        state.registers[1] = 5;
        const auto result = stencilExecutor.execute(
            *compiled, stencilPlan, memory, state, program.size(), &hotResults);
        if (result.status != XECStatus::BudgetExhausted) std::abort();
    });

    XECRegionResultCache missResults({
        .capacity = 64,
        .minimumRegionInstructions = 8,
        .maximumLiveInRegisters = 2,
        .maximumLiveOutRegisters = 2,
    });
    const auto memoMissStencil = benchmark(warmups, samples,
        [&](size_t iteration, bool measured) {
            XECMachineState state{};
            // Warmups and measured samples use disjoint input spaces. Therefore
            // every measured call is an exact result-cache miss by construction,
            // not merely a likely miss based on direct-map replacement.
            const uint64_t phaseBase = measured ? 0x100000000ULL : 0ULL;
            const uint64_t input = phaseBase + iteration;
            state.registers[0] = 3 + input;
            state.registers[1] = 5 + input * 17U;
            const auto result = stencilExecutor.execute(
                *compiled, stencilPlan, memory, state, program.size(), &missResults);
            if (result.status != XECStatus::BudgetExhausted) std::abort();
        });

    std::cout << "MosaicXEC CPU benchmark (dynamic dependent chain, "
              << program.size() << " XIR)\n";
    std::cout << "plan cold=" << coldPlanNs << " ns warm=" << warmPlanNs
              << " ns stencil-plan=" << stencilPlanNs << " ns\n";
    std::cout << "fastOps=" << compiled->fastOperations.size()
              << " elided=" << compiled->elidedInstructionCount
              << " folded=" << compiled->foldedInstructionCount
              << " replicatedWidth=" << static_cast<unsigned>(kXECReplicatedDispatchWidth)
              << " stencilWidth=" << static_cast<unsigned>(kXECStaticStencilWidth)
              << " stencilChunks=" << stencilPlan.chunks.size()
              << " stencilCoveredOps=" << stencilPlan.coveredFastOperations << '\n';
    std::cout << std::left << std::setw(22) << "tier"
              << std::right << std::setw(12) << "p50 ns" << std::setw(12)
              << "p95 ns" << std::setw(12) << "p99 ns" << std::setw(16)
              << "M XIR/s" << '\n';
    print("dynamic-baseline", baseline, program.size());
    print("replicated-8", replicated, program.size());
    print("static-stencil-3", staticStencil, program.size());
    print("stencil+memo hit eq", memoHit, program.size());
    print("stencil+memo miss", memoMissStencil, program.size());

    const auto hotStats = hotResults.snapshot();
    const auto missStats = missResults.snapshot();
    std::cout << "memo-hit cache hits=" << hotStats.hits
              << " misses=" << hotStats.misses << '\n';
    std::cout << "memo-miss cache hits=" << missStats.hits
              << " misses=" << missStats.misses << '\n';
    return 0;
}
