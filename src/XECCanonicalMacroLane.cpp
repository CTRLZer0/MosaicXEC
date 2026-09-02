/*
 * MosaicXEC — canonical CPU macro-lane execution
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECCanonicalMacroLane.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <new>
#include <string>
#include <thread>

#if defined(__APPLE__)
#include <pthread.h>
#include <sys/qos.h>
#endif

namespace mosaic::exec {
namespace {

inline constexpr size_t kAdmissionPathCacheEntries = 8;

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

[[nodiscard]] bool addChecked(uint64_t& destination, uint64_t value) noexcept {
    if (value > std::numeric_limits<uint64_t>::max() - destination)
        return false;
    destination += value;
    return true;
}

[[nodiscard]] bool multiplyChecked(uint64_t a, uint64_t b, uint64_t& output) noexcept {
    if (a != 0 && b > std::numeric_limits<uint64_t>::max() / a)
        return false;
    output = a * b;
    return true;
}

}  // namespace

struct XECCanonicalMacroLanePool::Impl {
    struct Payload {
        const XECCompiledProgram* program = nullptr;
        const XECCanonicalKernelPlan* canonical = nullptr;
        const XECCanonicalAOTPlan* plan = nullptr;
        const XECCanonicalAOTBatchPath* path = nullptr;
        XECVectorBatchState* states = nullptr;
        size_t stateCount = 0;
        uint64_t instructionBudget = 0;
        uint64_t expectedContexts = 0;
        uint64_t expectedDynamicInstructions = 0;
        uint32_t contextCountPerBatch = 0;
        XECCanonicalAOTX8Mode x8Mode = XECCanonicalAOTX8Mode::Vector4;
    };

    struct alignas(64) EpochSlot {
        std::atomic<uint64_t> generation{0};
    };

    struct alignas(64) Completion {
        std::atomic<uint64_t> generation{0};
    };

    struct alignas(64) ResultSlot {
        XECCanonicalMacroLaneResult value{};
    };

    struct AdmissionPathCacheEntry {
        const XECCompiledProgram* program = nullptr;
        const XECCanonicalKernelPlan* canonical = nullptr;
        const XECCanonicalAOTPlan* plan = nullptr;
        uint64_t startPC = 0;
        uint64_t instructionBudget = 0;
        XECCanonicalAOTBatchPath path{};
        bool occupied = false;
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

            uint32_t ready = readyWorkers.load(std::memory_order_acquire);
            while (ready != kXECCanonicalMacroLanePersistentWorkerCount) {
                readyWorkers.wait(ready, std::memory_order_relaxed);
                ready = readyWorkers.load(std::memory_order_acquire);
            }
        } catch (...) {
            stopWorkers();
            throw;
        }
    }

    ~Impl() { stopWorkers(); }

    void stopWorkers() noexcept {
        stopping.store(true, std::memory_order_release);
        for (auto& epoch : workerEpochs) {
            epoch.generation.fetch_add(1, std::memory_order_release);
            epoch.generation.notify_all();
        }
        for (auto& worker : workers) {
            if (worker.joinable())
                worker.join();
        }
    }

    void idleWait(uint32_t workerIndex, uint64_t observed) noexcept {
        auto& epoch = workerEpochs[workerIndex].generation;
        const bool maySpin =
            options.waitMode == XECCanonicalMacroLaneWaitMode::Spin &&
            spinEnabled[workerIndex].load(std::memory_order_acquire);
        if (maySpin) {
            while (!stopping.load(std::memory_order_acquire) &&
                   spinEnabled[workerIndex].load(std::memory_order_acquire) &&
                   epoch.load(std::memory_order_acquire) == observed) {
                std::atomic_signal_fence(std::memory_order_seq_cst);
            }
        } else {
            epoch.wait(observed, std::memory_order_relaxed);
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

    [[nodiscard]] const XECCanonicalAOTBatchPath* resolvePreparedPath(
        const XECCompiledProgram& program,
        const XECCanonicalKernelPlan& canonical,
        const XECCanonicalAOTPlan& plan,
        uint64_t startPC,
        uint64_t instructionBudget,
        std::array<bool, kAdmissionPathCacheEntries>& pinned) {
        for (size_t index = 0; index < admissionPathCache.size(); ++index) {
            auto& entry = admissionPathCache[index];
            if (entry.occupied && entry.program == &program &&
                entry.canonical == &canonical && entry.plan == &plan &&
                entry.startPC == startPC &&
                entry.instructionBudget == instructionBudget) {
                pinned[index] = true;
                return &entry.path;
            }
        }

        size_t selected = admissionPathCache.size();
        for (size_t probe = 0; probe < admissionPathCache.size(); ++probe) {
            const size_t index = (nextAdmissionPath + probe) % admissionPathCache.size();
            if (!pinned[index]) {
                selected = index;
                break;
            }
        }
        if (selected == admissionPathCache.size())
            return nullptr;

        auto& entry = admissionPathCache[selected];
        entry.occupied = false;
        entry.path = {};
        std::string diagnostic;
        if (!buildXECCanonicalAOTBatchPath(
                program, canonical, plan, startPC, instructionBudget,
                entry.path, diagnostic))
            return nullptr;

        entry.program = &program;
        entry.canonical = &canonical;
        entry.plan = &plan;
        entry.startPC = startPC;
        entry.instructionBudget = instructionBudget;
        entry.occupied = true;
        pinned[selected] = true;
        nextAdmissionPath = (selected + 1U) % admissionPathCache.size();
        return &entry.path;
    }

    [[nodiscard]] static XECCanonicalMacroLaneResult runPayload(
        const Payload& payload,
        XECCanonicalAOTCPUExecutor& executor) noexcept {
        XECCanonicalMacroLaneResult local{};
        if (payload.stateCount == 0) {
            local.succeeded = true;
            return local;
        }
        if (!payload.program || !payload.canonical || !payload.plan || !payload.path ||
            !payload.states || payload.contextCountPerBatch == 0)
            return local;

        const auto result = executor.executePreparedPackedStream(
            *payload.program, *payload.canonical, *payload.plan, *payload.path,
            std::span<XECVectorBatchState>(payload.states, payload.stateCount),
            payload.x8Mode);
        if (!result.completed || !result.usedVectorBackend() ||
            result.kernelCoveredInstructionsPerContext != payload.instructionBudget ||
            result.contextCount != payload.contextCountPerBatch ||
            result.completedBatches != payload.stateCount)
            return local;

        local.completedBatches = result.completedBatches;
        local.dynamicInstructions = payload.expectedDynamicInstructions;
        local.contexts = payload.expectedContexts;
        local.vectorBatches = static_cast<uint32_t>(payload.stateCount);
        local.usedVectorBackend = true;
        local.succeeded = true;
        return local;
    }

    void workerLoop(uint32_t logicalLane) noexcept {
#if defined(__APPLE__)
        applyCreatorQoS();
#endif
        const uint32_t workerIndex = logicalLane - 1U;
        uint64_t observed = 0;
        readyWorkers.fetch_add(1, std::memory_order_release);
        readyWorkers.notify_all();

        XECCanonicalAOTCPUExecutor executor;
        for (;;) {
            const uint64_t current =
                workerEpochs[workerIndex].generation.load(std::memory_order_acquire);
            if (current == observed) {
                idleWait(workerIndex, observed);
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
    std::array<EpochSlot, kXECCanonicalMacroLanePersistentWorkerCount> workerEpochs{};
    std::array<std::atomic<bool>, kXECCanonicalMacroLanePersistentWorkerCount> spinEnabled{};
    std::array<Payload, kXECCanonicalMacroLaneCount> payloads{};
    std::array<ResultSlot, kXECCanonicalMacroLaneCount> laneResults{};
    std::array<Completion, kXECCanonicalMacroLaneCount> completions{};
    std::array<AdmissionPathCacheEntry, kAdmissionPathCacheEntries> admissionPathCache{};
    size_t nextAdmissionPath = 0;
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

XECCanonicalAOTX8Mode XECCanonicalMacroLanePool::x8Mode() const noexcept {
    return impl_->options.x8Mode;
}

XECCanonicalMacroLaneDispatchResult XECCanonicalMacroLanePool::execute(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& plan,
    std::span<std::byte> memory,
    std::span<const XECCanonicalMacroLaneSubmission> submissions,
    uint64_t instructionBudget) {
    return execute(program, canonical, plan, memory, submissions,
                   instructionBudget, impl_->options.x8Mode);
}

XECCanonicalMacroLaneDispatchResult XECCanonicalMacroLanePool::execute(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& plan,
    std::span<std::byte> memory,
    std::span<const XECCanonicalMacroLaneSubmission> submissions,
    uint64_t instructionBudget,
    XECCanonicalAOTX8Mode x8Mode) {
    (void)memory;  // Prepared macro paths are canonical-only and never touch memory.
    XECCanonicalMacroLaneDispatchResult output;
    if (submissions.empty() || submissions.size() > kXECCanonicalMacroLaneCount ||
        instructionBudget == 0 || !plansMatch(program, canonical, plan) ||
        !xecValidCPUX8Topology(x8Mode)) {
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

    std::array<bool, kAdmissionPathCacheEntries> pinnedPaths{};
    for (size_t logicalLane = 0; logicalLane < submissions.size(); ++logicalLane) {
        impl_->laneResults[logicalLane].value = {};
        const auto& submission = submissions[logicalLane];
        if (!submission.states || submission.stateCount == 0 ||
            submission.stateCount > std::numeric_limits<uint32_t>::max()) {
            output.status = XECCanonicalMacroLaneDispatchStatus::InvalidArguments;
            return output;
        }

        const XECVectorBatchState& first = submission.states[0];
        if (!first.validContextCount() ||
            first.status[0] != static_cast<uint32_t>(XECStatus::Running) ||
            (x8Mode != XECCanonicalAOTX8Mode::Vector4 &&
             first.contextCount != kXECVectorBatchMaxContexts)) {
            output.status = XECCanonicalMacroLaneDispatchStatus::NonCanonicalWork;
            return output;
        }
        const uint32_t contextCount = first.contextCount;
        const uint64_t startPC = first.programCounter[0];

        for (size_t index = 0; index < submission.stateCount; ++index) {
            const XECVectorBatchState& state = submission.states[index];
            if (!state.validContextCount() || state.contextCount != contextCount ||
                state.programCounter[0] != startPC ||
                state.status[0] != static_cast<uint32_t>(XECStatus::Running)) {
                output.status = XECCanonicalMacroLaneDispatchStatus::NonCanonicalWork;
                return output;
            }
        }

        const XECCanonicalAOTBatchPath* path = impl_->resolvePreparedPath(
            program, canonical, plan, startPC, instructionBudget, pinnedPaths);
        if (!path) {
            output.status = XECCanonicalMacroLaneDispatchStatus::NonCanonicalWork;
            return output;
        }

        uint64_t expectedContexts = 0;
        uint64_t expectedDynamicInstructions = 0;
        if (!multiplyChecked(
                static_cast<uint64_t>(submission.stateCount), contextCount,
                expectedContexts) ||
            !multiplyChecked(
                expectedContexts, instructionBudget,
                expectedDynamicInstructions)) {
            output.status = XECCanonicalMacroLaneDispatchStatus::InvalidArguments;
            return output;
        }

        impl_->payloads[logicalLane] = {
            .program = &program,
            .canonical = &canonical,
            .plan = &plan,
            .path = path,
            .states = submission.states,
            .stateCount = submission.stateCount,
            .instructionBudget = instructionBudget,
            .expectedContexts = expectedContexts,
            .expectedDynamicInstructions = expectedDynamicInstructions,
            .contextCountPerBatch = contextCount,
            .x8Mode = x8Mode,
        };
    }

    // Activate spin only after all submissions are admitted. Rejected work never
    // leaves a peer consuming scheduler/power budget. Inactive peers stay parked.
    for (uint32_t worker = 0;
         worker < kXECCanonicalMacroLanePersistentWorkerCount; ++worker) {
        const bool active = (worker + 1U) < submissions.size();
        impl_->spinEnabled[worker].store(active, std::memory_order_release);
    }

    XECCanonicalAOTCPUExecutor inlineExecutor;
    if (submissions.size() == 1) {
        impl_->laneResults[0].value =
            Impl::runPayload(impl_->payloads[0], inlineExecutor);
    } else {
        std::array<uint64_t, kXECCanonicalMacroLanePersistentWorkerCount> targets{};

        for (uint32_t logicalLane = 1;
             logicalLane < submissions.size(); ++logicalLane) {
            const uint32_t workerIndex = logicalLane - 1U;
            uint64_t target = impl_->workerEpochs[workerIndex].generation.load(
                std::memory_order_relaxed) + 1U;
            if (target == 0)
                target = 1;
            targets[workerIndex] = target;
            impl_->workerEpochs[workerIndex].generation.store(
                target, std::memory_order_release);
            impl_->workerEpochs[workerIndex].generation.notify_one();
        }

        impl_->laneResults[0].value =
            Impl::runPayload(impl_->payloads[0], inlineExecutor);

        for (uint32_t logicalLane = 1;
             logicalLane < submissions.size(); ++logicalLane) {
            impl_->completionWait(logicalLane, targets[logicalLane - 1U]);
        }
    }

    output.activeMacroLanes = static_cast<uint32_t>(submissions.size());
    output.status = XECCanonicalMacroLaneDispatchStatus::Success;
    for (uint32_t logicalLane = 0; logicalLane < submissions.size(); ++logicalLane) {
        output.lanes[logicalLane] = impl_->laneResults[logicalLane].value;
        if (!output.lanes[logicalLane].succeeded) {
            output.status = XECCanonicalMacroLaneDispatchStatus::WorkerFailure;
            return output;
        }
        if (!addChecked(
                output.dynamicInstructions,
                output.lanes[logicalLane].dynamicInstructions) ||
            !addChecked(output.contexts, output.lanes[logicalLane].contexts)) {
            output.status = XECCanonicalMacroLaneDispatchStatus::WorkerFailure;
            return output;
        }
    }
    return output;
}

}  // namespace mosaic::exec
