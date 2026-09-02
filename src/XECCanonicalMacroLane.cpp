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

#if defined(__APPLE__)
#include <pthread.h>
#include <sys/qos.h>
#endif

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

    struct alignas(64) ResultSlot {
        XECCanonicalMacroLaneResult value{};
    };

    explicit Impl(XECCanonicalMacroLanePoolOptions value)
        : options(value) {
#if defined(__APPLE__)
        creatorQoS = qos_class_self();
#endif
        try {
            for (uint32_t worker = 0;
                 worker < kXECCanonicalMacroLanePersistentWorkerCount; ++worker) {
                const uint32_t logicalLane = worker + 1U;
                workers[worker] =
                    std::thread([this, logicalLane] { workerLoop(logicalLane); });
            }

            // First-dispatch barrier. Every persistent worker installs epoch 0
            // before construction completes; execute() can therefore never
            // publish an epoch that a late worker mistakes for its baseline.
            uint32_t ready = readyWorkers.load(std::memory_order_acquire);
            while (ready != kXECCanonicalMacroLanePersistentWorkerCount) {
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

    void completionWait(uint32_t logicalLane, uint64_t target) noexcept {
        if (options.waitMode == XECCanonicalMacroLaneWaitMode::Spin) {
            while (completions[logicalLane].generation.load(std::memory_order_acquire) !=
                   target) {
                std::atomic_signal_fence(std::memory_order_seq_cst);
            }
        } else {
            uint64_t observed = completions[logicalLane].generation.load(
                std::memory_order_acquire);
            while (observed != target) {
                completions[logicalLane].generation.wait(
                    observed, std::memory_order_relaxed);
                observed = completions[logicalLane].generation.load(
                    std::memory_order_acquire);
            }
        }
    }

#if defined(__APPLE__)
    void applyCreatorQoS() const noexcept {
        if (creatorQoS != QOS_CLASS_UNSPECIFIED)
            (void)pthread_set_qos_class_self_np(creatorQoS, 0);
    }
#endif

    [[nodiscard]] static XECCanonicalMacroLaneResult runPayload(
        const Payload& payload,
        XECCanonicalAOTCPUExecutor& executor) noexcept {
        XECCanonicalMacroLaneResult local{};
        local.succeeded = true;
        if (payload.stateCount == 0)
            return local;
        if (!payload.program || !payload.canonical || !payload.plan || !payload.states) {
            local.succeeded = false;
            return local;
        }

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
        return local;
    }

    void workerLoop(uint32_t logicalLane) noexcept {
#if defined(__APPLE__)
        // std::thread does not express XEC's synchronous scheduling intent. Match
        // the creator/caller domain explicitly so delegating a macro-lane does
        // not silently demote it to a lower QoS class on Apple platforms.
        applyCreatorQoS();
#endif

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

            const Payload payload = payloads[logicalLane];
            laneResults[logicalLane].value = runPayload(payload, executor);
            completions[logicalLane].generation.store(
                current, std::memory_order_release);
            completions[logicalLane].generation.notify_one();
        }
    }

    XECCanonicalMacroLanePoolOptions options{};
    std::array<std::thread, kXECCanonicalMacroLanePersistentWorkerCount> workers{};
    std::array<Payload, kXECCanonicalMacroLaneCount> payloads{};
    std::array<ResultSlot, kXECCanonicalMacroLaneCount> laneResults{};
    std::array<Completion, kXECCanonicalMacroLaneCount> completions{};
    std::atomic<uint64_t> generation{0};
    std::atomic<uint32_t> readyWorkers{0};
    std::atomic<bool> stopping{false};
    std::atomic_flag dispatching = ATOMIC_FLAG_INIT;
#if defined(__APPLE__)
    qos_class_t creatorQoS = QOS_CLASS_UNSPECIFIED;
#endif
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
        impl_->laneResults[lane].value = {};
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

    XECCanonicalAOTCPUExecutor inlineExecutor;
    if (submissions.size() == 1) {
        // Preserve the validated direct-x8 scheduling domain for the first
        // macro-lane. With no peer work there is no reason to publish an epoch
        // or hand the only batch to another thread.
        impl_->laneResults[0].value =
            Impl::runPayload(impl_->payloads[0], inlineExecutor);
    } else {
        uint64_t target = impl_->generation.load(std::memory_order_relaxed) + 1U;
        if (target == 0)
            target = 1;
        impl_->generation.store(target, std::memory_order_release);
        impl_->generation.notify_all();

        // Lane zero executes concurrently on the caller while lanes one through
        // three are already observing the published epoch on persistent workers.
        impl_->laneResults[0].value =
            Impl::runPayload(impl_->payloads[0], inlineExecutor);

        // The epoch wakes all three persistent workers. Waiting for all of them
        // keeps payload/result storage quiescent before a subsequent dispatch,
        // including x2/x3 cases with inactive worker payloads.
        for (uint32_t logicalLane = 1;
             logicalLane < kXECCanonicalMacroLaneCount; ++logicalLane) {
            impl_->completionWait(logicalLane, target);
        }
    }

    output.activeMacroLanes = static_cast<uint32_t>(submissions.size());
    output.status = XECCanonicalMacroLaneDispatchStatus::Success;
    for (uint32_t lane = 0; lane < submissions.size(); ++lane) {
        output.lanes[lane] = impl_->laneResults[lane].value;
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
