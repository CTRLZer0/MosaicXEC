/*
 * MosaicXEC — canonical CPU macro-lane execution
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECCanonicalMacroLane.h>

#include <algorithm>
#include <atomic>
#include <limits>
#include <new>
#include <thread>

namespace mosaic::exec {
namespace {

[[nodiscard]] bool plansMatch(const XECCompiledProgram& program,
                              const XECCanonicalKernelPlan& canonical,
                              const XECCanonicalAOTPlan& plan) noexcept {
    if (canonical.regions.size() != program.regions.size() ||
        plan.regions.size() != program.regions.size())
        return false;
    if (canonical.executionPlanIdentity != 0 && program.executionPlanIdentity != 0 &&
        canonical.executionPlanIdentity != program.executionPlanIdentity)
        return false;
    if (plan.executionPlanIdentity != 0 && program.executionPlanIdentity != 0 &&
        plan.executionPlanIdentity != program.executionPlanIdentity)
        return false;
    return true;
}

/// Macro-lanes currently admit only regions represented by the bounded pure
/// canonical catalog. This prevents a parallel worker from silently entering a
/// scalar fallback that might touch shared guest memory without ownership.
[[nodiscard]] bool canonicalOnlyForBudget(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& plan,
    const XECVectorBatchState& state,
    uint64_t instructionBudget) noexcept {
    if (!plansMatch(program, canonical, plan) || program.empty() ||
        program.regionByPC.size() != program.instructions.size() ||
        !state.validContextCount() || !state.lockstep() || instructionBudget == 0 ||
        state.status[0] != static_cast<uint32_t>(XECStatus::Running))
        return false;

    uint64_t consumed = 0;
    uint64_t pc = state.programCounter[0];
    while (consumed < instructionBudget) {
        if (pc >= program.instructions.size())
            return false;
        const uint32_t token = program.regionByPC[static_cast<size_t>(pc)];
        if (token == 0 || token > program.regions.size() ||
            token > canonical.regions.size() || token > plan.regions.size())
            return false;
        const uint32_t regionIndex = token - 1U;
        const auto& region = program.regions[regionIndex];
        const auto& canonicalRegion = canonical.regions[regionIndex];
        const auto& planned = plan.regions[regionIndex];
        if (!canonicalRegion.enabled || !planned.enabled ||
            planned.kind == XECCanonicalAOTKernelKind::None ||
            region.startPC != pc || region.instructionCount == 0 ||
            region.instructionCount > instructionBudget - consumed)
            return false;
        consumed += region.instructionCount;
        pc += region.instructionCount;
    }
    return consumed == instructionBudget;
}

[[nodiscard]] bool addChecked(uint64_t& destination, uint64_t value) noexcept {
    if (value > std::numeric_limits<uint64_t>::max() - destination)
        return false;
    destination += value;
    return true;
}

}  // namespace

struct XECCanonicalMacroLanePool::Impl {
    struct Payload {
        const XECCompiledProgram* program = nullptr;
        const XECCanonicalKernelPlan* canonical = nullptr;
        const XECCanonicalAOTPlan* plan = nullptr;
        std::byte* memory = nullptr;
        size_t memorySize = 0;
        XECVectorBatchState* states = nullptr;
        size_t stateCount = 0;
        uint64_t instructionBudget = 0;
    };

    struct alignas(64) Completion {
        std::atomic<uint64_t> generation{0};
    };

    explicit Impl(XECCanonicalMacroLanePoolOptions value)
        : options(value) {
        try {
            for (uint32_t index = 0; index < kXECCanonicalMacroLaneCount; ++index)
                workers[index] = std::thread([this, index] { workerLoop(index); });

            // First-dispatch barrier. A worker must install its local observed
            // epoch before the constructor returns; otherwise it could start
            // after generation 1 is published, sample 1 as its initial value,
            // and wait forever for generation 2.
            uint32_t ready = readyWorkers.load(std::memory_order_acquire);
            while (ready != kXECCanonicalMacroLaneCount) {
                readyWorkers.wait(ready, std::memory_order_relaxed);
                ready = readyWorkers.load(std::memory_order_acquire);
            }
        } catch (...) {
            stopping.store(true, std::memory_order_release);
            generation.fetch_add(1, std::memory_order_release);
            generation.notify_all();
            for (auto& worker : workers) {
                if (worker.joinable())
                    worker.join();
            }
            throw;
        }
    }

    ~Impl() {
        stopping.store(true, std::memory_order_release);
        generation.fetch_add(1, std::memory_order_release);
        generation.notify_all();
        for (auto& worker : workers) {
            if (worker.joinable())
                worker.join();
        }
    }

    void idleWait(uint64_t observed) noexcept {
        if (options.waitMode == XECCanonicalMacroLaneWaitMode::Spin) {
            while (!stopping.load(std::memory_order_acquire) &&
                   generation.load(std::memory_order_acquire) == observed) {
                std::atomic_signal_fence(std::memory_order_seq_cst);
            }
        } else {
            generation.wait(observed, std::memory_order_relaxed);
        }
    }

    void completionWait(uint32_t lane, uint64_t target) noexcept {
        if (options.waitMode == XECCanonicalMacroLaneWaitMode::Spin) {
            while (completions[lane].generation.load(std::memory_order_acquire) != target)
                std::atomic_signal_fence(std::memory_order_seq_cst);
        } else {
            uint64_t observed = completions[lane].generation.load(std::memory_order_acquire);
            while (observed != target) {
                completions[lane].generation.wait(observed, std::memory_order_relaxed);
                observed = completions[lane].generation.load(std::memory_order_acquire);
            }
        }
    }

    void workerLoop(uint32_t lane) noexcept {
        // Generation is initialized to zero. Do not sample the shared generation
        // here: a late-starting worker sampling the first published epoch is the
        // lost-first-dispatch race guarded by readyWorkers.
        uint64_t observed = 0;
        readyWorkers.fetch_add(1, std::memory_order_release);
        readyWorkers.notify_all();

        XECCanonicalAOTCPUExecutor executor;
        for (;;) {
            const uint64_t current = generation.load(std::memory_order_acquire);
            if (current == observed) {
                idleWait(observed);
                continue;
            }
            observed = current;
            if (stopping.load(std::memory_order_acquire))
                return;

            const Payload payload = payloads[lane];
            XECCanonicalMacroLaneResult local{};
            local.succeeded = true;
            if (payload.stateCount != 0) {
                std::span<std::byte> memory(payload.memory, payload.memorySize);
                for (size_t index = 0; index < payload.stateCount; ++index) {
                    XECVectorBatchState& state = payload.states[index];
                    const auto result = executor.executePackedBatch(
                        *payload.program, *payload.canonical, *payload.plan,
                        memory, state, payload.instructionBudget);
                    if (result.kernelCoveredInstructionsPerContext !=
                            payload.instructionBudget ||
                        result.contextCount != state.contextCount) {
                        local.succeeded = false;
                        break;
                    }
                    for (uint32_t context = 0; context < state.contextCount; ++context) {
                        if (result.status[context] != XECStatus::BudgetExhausted) {
                            local.succeeded = false;
                            break;
                        }
                    }
                    if (!local.succeeded)
                        break;

                    const uint64_t dynamic =
                        result.kernelCoveredInstructionsPerContext * state.contextCount;
                    if (!addChecked(local.dynamicInstructions, dynamic) ||
                        !addChecked(local.contexts, state.contextCount)) {
                        local.succeeded = false;
                        break;
                    }
                    ++local.completedBatches;
                    if (result.usedVectorBackend()) {
                        local.usedVectorBackend = true;
                        ++local.vectorBatches;
                    }
                }
            }
            laneResults[lane] = local;
            completions[lane].generation.store(current, std::memory_order_release);
            completions[lane].generation.notify_one();
        }
    }

    XECCanonicalMacroLanePoolOptions options{};
    std::array<std::thread, kXECCanonicalMacroLaneCount> workers{};
    std::array<Payload, kXECCanonicalMacroLaneCount> payloads{};
    std::array<XECCanonicalMacroLaneResult, kXECCanonicalMacroLaneCount> laneResults{};
    std::array<Completion, kXECCanonicalMacroLaneCount> completions{};
    std::atomic<uint64_t> generation{0};
    std::atomic<uint32_t> readyWorkers{0};
    std::atomic<bool> stopping{false};
    std::atomic_flag dispatching = ATOMIC_FLAG_INIT;
};

XECCanonicalMacroLanePool::XECCanonicalMacroLanePool(
    XECCanonicalMacroLanePoolOptions options)
    : impl_(std::make_unique<Impl>(options)) {}

XECCanonicalMacroLanePool::~XECCanonicalMacroLanePool() = default;

XECCanonicalMacroLaneWaitMode XECCanonicalMacroLanePool::waitMode() const noexcept {
    return impl_->options.waitMode;
}

XECCanonicalMacroLaneDispatchResult XECCanonicalMacroLanePool::execute(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& plan,
    std::span<std::byte> memory,
    std::span<const XECCanonicalMacroLaneSubmission> submissions,
    uint64_t instructionBudget) {
    XECCanonicalMacroLaneDispatchResult output;
    if (submissions.empty() || submissions.size() > kXECCanonicalMacroLaneCount ||
        instructionBudget == 0 || !plansMatch(program, canonical, plan)) {
        output.status = XECCanonicalMacroLaneDispatchStatus::InvalidArguments;
        return output;
    }
    if (impl_->dispatching.test_and_set(std::memory_order_acquire)) {
        output.status = XECCanonicalMacroLaneDispatchStatus::Busy;
        return output;
    }
    struct DispatchGuard {
        std::atomic_flag& flag;
        ~DispatchGuard() { flag.clear(std::memory_order_release); }
    } guard{impl_->dispatching};

    for (size_t lane = 0; lane < submissions.size(); ++lane) {
        const auto& submission = submissions[lane];
        if (!submission.states || submission.stateCount == 0) {
            output.status = XECCanonicalMacroLaneDispatchStatus::InvalidArguments;
            return output;
        }
        for (size_t index = 0; index < submission.stateCount; ++index) {
            if (!canonicalOnlyForBudget(
                    program, canonical, plan, submission.states[index],
                    instructionBudget)) {
                output.status = XECCanonicalMacroLaneDispatchStatus::NonCanonicalWork;
                return output;
            }
        }
    }

    for (uint32_t lane = 0; lane < kXECCanonicalMacroLaneCount; ++lane) {
        impl_->laneResults[lane] = {};
        if (lane < submissions.size()) {
            const auto& submission = submissions[lane];
            impl_->payloads[lane] = {
                .program = &program,
                .canonical = &canonical,
                .plan = &plan,
                .memory = memory.data(),
                .memorySize = memory.size(),
                .states = submission.states,
                .stateCount = submission.stateCount,
                .instructionBudget = instructionBudget,
            };
        } else {
            impl_->payloads[lane] = {};
        }
    }

    uint64_t target = impl_->generation.load(std::memory_order_relaxed) + 1U;
    if (target == 0)
        target = 1;
    impl_->generation.store(target, std::memory_order_release);
    impl_->generation.notify_all();

    // The global epoch wakes all four persistent workers. Waiting for all of
    // them keeps payload/result storage quiescent before a subsequent dispatch,
    // including the macro-x1/x2 cases where some workers carry an empty payload.
    for (uint32_t lane = 0; lane < kXECCanonicalMacroLaneCount; ++lane)
        impl_->completionWait(lane, target);

    output.activeMacroLanes = static_cast<uint32_t>(submissions.size());
    output.status = XECCanonicalMacroLaneDispatchStatus::Success;
    for (uint32_t lane = 0; lane < submissions.size(); ++lane) {
        output.lanes[lane] = impl_->laneResults[lane];
        if (!output.lanes[lane].succeeded) {
            output.status = XECCanonicalMacroLaneDispatchStatus::WorkerFailure;
            return output;
        }
        if (!addChecked(output.dynamicInstructions, output.lanes[lane].dynamicInstructions) ||
            !addChecked(output.contexts, output.lanes[lane].contexts)) {
            output.status = XECCanonicalMacroLaneDispatchStatus::WorkerFailure;
            return output;
        }
    }
    return output;
}

}  // namespace mosaic::exec
