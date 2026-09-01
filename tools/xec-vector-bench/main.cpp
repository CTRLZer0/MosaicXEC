/* MosaicXEC dispatchless/SIMD benchmark. SPDX-License-Identifier: AGPL-3.0-only */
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

#include <mosaic/exec/XECDispatchlessExecutor.h>
#include <mosaic/exec/XECExecutionPlanCache.h>
#include <mosaic/exec/XECReplicatedExecutor.h>
#include <mosaic/exec/XECSIMDExecutor.h>
#include <mosaic/exec/XECVectorBackend.h>
#include <mosaic/exec/XECWaveKernelPlan.h>

namespace {
using Clock = std::chrono::steady_clock;
using namespace mosaic::exec;

volatile uint64_t gChecksum = 0;

struct Distribution {
    uint64_t minimum = 0;
    double p50 = 0;
    double p95 = 0;
    double p99 = 0;
    uint64_t maximum = 0;
};

XIRInstruction op(XIROpcode code, uint32_t d = 0, uint32_t a = 0,
                  uint32_t b = 0, uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), d, a, b, imm};
}

std::vector<XIRInstruction> makeSerialChain() {
    std::vector<XIRInstruction> program;
    program.reserve(256);
    for (size_t i = 0; i < 32; ++i) {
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

std::vector<XIRInstruction> makeParallelWaves() {
    constexpr std::array opcodes = {
        XIROpcode::Add, XIROpcode::BitXor, XIROpcode::Subtract,
        XIROpcode::BitAnd, XIROpcode::BitOr, XIROpcode::ShiftLeft,
        XIROpcode::ShiftRight, XIROpcode::Add,
    };
    std::vector<XIRInstruction> program;
    program.reserve(256);
    for (uint32_t wave = 0; wave < 16; ++wave) {
        const uint32_t sourceBase = (wave & 1U) == 0 ? 0U : 16U;
        const uint32_t destinationBase = sourceBase == 0 ? 16U : 0U;
        const XIROpcode opcode = opcodes[wave % opcodes.size()];
        for (uint32_t lane = 0; lane < 16; ++lane) {
            program.push_back(op(
                opcode,
                destinationBase + lane,
                sourceBase + lane,
                sourceBase + ((lane + 1U) & 15U)));
        }
    }
    return program;
}

uint64_t elapsed(Clock::time_point start, Clock::time_point end) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
}

Distribution summarize(std::vector<uint64_t> values) {
    if (values.empty()) return {};
    std::sort(values.begin(), values.end());
    const auto percentile = [&](double p) {
        const double position = p * static_cast<double>(values.size() - 1);
        const size_t low = static_cast<size_t>(position);
        const size_t high = std::min(low + 1, values.size() - 1);
        const double fraction = position - static_cast<double>(low);
        return static_cast<double>(values[low]) * (1.0 - fraction) +
               static_cast<double>(values[high]) * fraction;
    };
    return {
        .minimum = values.front(),
        .p50 = percentile(.50),
        .p95 = percentile(.95),
        .p99 = percentile(.99),
        .maximum = values.back(),
    };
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

template <typename Run>
Distribution benchmark(size_t warmups, size_t samples, Run&& run) {
    std::vector<uint64_t> timings;
    timings.reserve(samples);
    for (size_t i = 0; i < warmups; ++i)
        gChecksum = gChecksum ^ run(i);
    for (size_t i = 0; i < samples; ++i) {
        const auto start = Clock::now();
        const uint64_t checksum = run(i + warmups);
        const auto end = Clock::now();
        gChecksum = gChecksum ^ checksum;
        timings.push_back(elapsed(start, end));
    }
    return summarize(std::move(timings));
}

void print(const char* label, const Distribution& timing, uint64_t xirPerCall) {
    const double throughput = timing.p50 == 0.0
        ? 0.0 : static_cast<double>(xirPerCall) * 1000.0 / timing.p50;
    std::cout << std::left << std::setw(28) << label
              << std::right << std::setw(10) << timing.minimum
              << std::setw(12) << std::fixed << std::setprecision(1) << timing.p50
              << std::setw(12) << timing.p95 << std::setw(12) << timing.p99
              << std::setw(10) << timing.maximum
              << std::setw(16) << throughput << '\n';
}

std::shared_ptr<const XECCompiledProgram> compile(
    XECExecutionPlanCache& cache,
    const std::vector<XIRInstruction>& program,
    uint32_t liveOut,
    std::string& diagnostic) {
    std::shared_ptr<const XECCompiledProgram> compiled;
    bool hit = false;
    if (!cache.getOrCompile(
            program, compiled, hit, diagnostic,
            {.boundaryLiveRegisterMask = liveOut}))
        return {};
    return compiled;
}

}  // namespace

int main(int argc, char** argv) {
    const size_t samples = argc > 1 ? parseCount(argv[1], 5000) : 5000;
    const size_t warmups = argc > 2 ? parseCount(argv[2], 500) : 500;
    std::array<std::byte, 1> memory{};
    XECExecutionPlanCache planCache;
    XECReplicatedCPUExecutor replicated;
    XECDispatchlessCPUExecutor dispatchless;
    XECSIMDCPUExecutor simd;
    std::string diagnostic;

    const auto serial = makeSerialChain();
    constexpr uint32_t serialLiveOut = (uint32_t{1} << 0) | (uint32_t{1} << 1);
    const auto serialCompiled = compile(planCache, serial, serialLiveOut, diagnostic);
    if (!serialCompiled) {
        std::cerr << diagnostic << '\n';
        return 1;
    }

    const auto parallel = makeParallelWaves();
    constexpr uint32_t parallelLiveOut = 0x0000ffffU;
    const auto parallelCompiled = compile(planCache, parallel, parallelLiveOut, diagnostic);
    if (!parallelCompiled) {
        std::cerr << diagnostic << '\n';
        return 2;
    }
    XECWaveKernelPlan parallelPlan;
    if (!buildXECWaveKernelPlan(*parallelCompiled, parallelPlan, diagnostic)) {
        std::cerr << diagnostic << '\n';
        return 3;
    }

    const auto serialReplicated = benchmark(warmups, samples, [&](size_t iteration) {
        XECMachineState state{};
        state.registers[0] = 3 + iteration;
        state.registers[1] = 5 + iteration * 17U;
        const auto result = replicated.execute(
            *serialCompiled, memory, state, serial.size());
        if (result.status != XECStatus::BudgetExhausted) std::abort();
        return state.registers[0] ^ state.registers[1];
    });

    const auto serialPair = benchmark(warmups, samples, [&](size_t iteration) {
        XECMachineState first{};
        first.registers[0] = 3 + iteration;
        first.registers[1] = 5 + iteration * 17U;
        XECMachineState second{};
        second.registers[0] = 0x10003U + iteration;
        second.registers[1] = 0x20005U + iteration * 19U;
        const auto result = simd.executePair(
            *serialCompiled, memory, first, second, serial.size());
        if (result.first.status != XECStatus::BudgetExhausted ||
            result.second.status != XECStatus::BudgetExhausted)
            std::abort();
        return first.registers[0] ^ first.registers[1] ^
               second.registers[0] ^ second.registers[1];
    });

    const auto parallelReplicated = benchmark(warmups, samples, [&](size_t iteration) {
        XECMachineState state{};
        for (uint32_t index = 0; index < 16; ++index)
            state.registers[index] = 0x100U + index * 17U + iteration;
        const auto result = replicated.execute(
            *parallelCompiled, memory, state, parallel.size());
        if (result.status != XECStatus::BudgetExhausted) std::abort();
        return state.registers[0] ^ state.registers[7] ^ state.registers[15];
    });

    const auto parallelDispatchless = benchmark(warmups, samples, [&](size_t iteration) {
        XECMachineState state{};
        for (uint32_t index = 0; index < 16; ++index)
            state.registers[index] = 0x100U + index * 17U + iteration;
        const auto result = dispatchless.execute(
            *parallelCompiled, parallelPlan, memory, state, parallel.size());
        if (result.status != XECStatus::BudgetExhausted) std::abort();
        return state.registers[0] ^ state.registers[7] ^ state.registers[15];
    });

    const auto parallelSIMD = benchmark(warmups, samples, [&](size_t iteration) {
        XECMachineState state{};
        for (uint32_t index = 0; index < 16; ++index)
            state.registers[index] = 0x100U + index * 17U + iteration;
        const auto result = simd.execute(
            *parallelCompiled, parallelPlan, memory, state, parallel.size());
        if (result.status != XECStatus::BudgetExhausted) std::abort();
        return state.registers[0] ^ state.registers[7] ^ state.registers[15];
    });

    const auto capabilities = xecVectorCapabilities();
    std::cout << "MosaicXEC vector benchmark: backend="
              << (capabilities.backend == XECVectorBackend::NEON128 ? "NEON128" : "scalar")
              << " vectorBits=" << capabilities.vectorBits
              << " lanes64=" << static_cast<unsigned>(capabilities.lanes64)
              << " warmups=" << warmups << " samples=" << samples << '\n';
    std::cout << "serial: sourceXIR=" << serial.size()
              << " fastOps=" << serialCompiled->fastOperations.size()
              << " elided=" << serialCompiled->elidedInstructionCount
              << " folded=" << serialCompiled->foldedInstructionCount << '\n';
    std::cout << "parallel: sourceXIR=" << parallel.size()
              << " fastOps=" << parallelCompiled->fastOperations.size()
              << " elided=" << parallelCompiled->elidedInstructionCount
              << " folded=" << parallelCompiled->foldedInstructionCount
              << " groups=" << parallelPlan.groups.size()
              << " maxWave=" << parallelPlan.maximumParallelWidth
              << " simdPairOps=" << parallelPlan.simdPairOperations << '\n';
    std::cout << std::left << std::setw(28) << "tier"
              << std::right << std::setw(10) << "min ns"
              << std::setw(12) << "p50 ns" << std::setw(12) << "p95 ns"
              << std::setw(12) << "p99 ns" << std::setw(10) << "max ns"
              << std::setw(16) << "M raw XIR/s" << '\n';
    print("serial replicated-8", serialReplicated, serial.size());
    // Two complete contexts execute per timed call: report aggregate raw XIR/s.
    print("serial NEON context-x2", serialPair, serial.size() * 2U);
    print("parallel replicated-8", parallelReplicated, parallel.size());
    print("parallel dispatchless", parallelDispatchless, parallel.size());
    print("parallel SIMD/NEON", parallelSIMD, parallel.size());
    std::cout << "checksum=" << gChecksum << '\n';
    return 0;
}
