/*
 * MosaicXEC — prepared-program execution facade
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECExecutionEngine.h>

#include <algorithm>

#include <mosaic/exec/XECDispatchlessExecutor.h>
#include <mosaic/exec/XECReplicatedExecutor.h>

namespace mosaic::exec {
namespace {

[[nodiscard]] bool canonicalRegionAtPC(
    const XECPreparedProgram& prepared,
    size_t pc,
    uint32_t& regionIndex) noexcept {
    regionIndex = 0;
    const auto* program = prepared.compiled();
    if (!program || pc >= program->regionByPC.size())
        return false;
    const uint32_t token = program->regionByPC[pc];
    if (token == 0 || token > program->regions.size() ||
        token > prepared.canonicalAOTPlan().regions.size())
        return false;
    const auto& sourceRegion = program->regions[token - 1];
    const auto& aotRegion = prepared.canonicalAOTPlan().regions[token - 1];
    if (!aotRegion.enabled || aotRegion.kind == XECCanonicalAOTKernelKind::None ||
        sourceRegion.startPC != pc || sourceRegion.instructionCount == 0)
        return false;
    regionIndex = token - 1;
    return true;
}

[[nodiscard]] bool dispatchlessRegionAtPC(
    const XECPreparedProgram& prepared,
    size_t pc,
    uint32_t& regionIndex) noexcept {
    regionIndex = 0;
    const auto* program = prepared.compiled();
    if (!program || !prepared.options_.enableDispatchlessWaves ||
        pc >= program->regionByPC.size())
        return false;
    const uint32_t token = program->regionByPC[pc];
    if (token == 0 || token > program->regions.size() ||
        token > prepared.wavePlan().regions.size())
        return false;
    const auto& region = program->regions[token - 1];
    const auto& planned = prepared.wavePlan().regions[token - 1];
    if (region.constant || region.startPC != pc || region.instructionCount == 0 ||
        !planned.enabled || planned.groupCount >= region.operationCount)
        return false;
    regionIndex = token - 1;
    return true;
}

[[nodiscard]] size_t nextCanonicalStart(
    const XECPreparedProgram& prepared,
    size_t afterPC) noexcept {
    const auto* program = prepared.compiled();
    if (!program || afterPC >= program->instructions.size())
        return program ? program->instructions.size() : 0;
    for (size_t pc = afterPC; pc < program->instructions.size(); ++pc) {
        uint32_t regionIndex = 0;
        if (canonicalRegionAtPC(prepared, pc, regionIndex))
            return pc;
    }
    return program->instructions.size();
}

void finalizeTelemetry(XECPreparedExecutionTelemetry* telemetry) noexcept {
    if (!telemetry)
        return;
    const uint32_t usedTiers =
        (telemetry->canonicalInstructions != 0 ? 1U : 0U) +
        (telemetry->dispatchlessInstructions != 0 ? 1U : 0U) +
        (telemetry->replicatedInstructions != 0 ? 1U : 0U);
    if (usedTiers > 1) {
        telemetry->tier = XECPreparedExecutionTier::Hybrid;
    } else if (telemetry->canonicalInstructions != 0) {
        telemetry->tier = XECPreparedExecutionTier::CanonicalAOT;
    } else if (telemetry->dispatchlessInstructions != 0) {
        telemetry->tier = XECPreparedExecutionTier::DispatchlessWave;
    } else {
        telemetry->tier = XECPreparedExecutionTier::Replicated;
    }
}

}  // namespace

XECExecutionEngine::XECExecutionEngine(XECExecutionPlanCacheLimits limits)
    : planCache_(limits) {}

bool XECExecutionEngine::prepare(
    std::span<const XIRInstruction> source,
    XECPreparedProgram& output,
    std::string& diagnostic,
    XECPreparedProgramOptions options) {
    output = {};
    diagnostic.clear();

    std::shared_ptr<const XECCompiledProgram> compiled;
    bool cacheHit = false;
    if (!planCache_.getOrCompile(
            source, compiled, cacheHit, diagnostic,
            {.boundaryLiveRegisterMask = options.boundaryLiveRegisterMask}))
        return false;
    if (!compiled) {
        diagnostic = "XEC execution-plan cache returned an empty prepared program";
        return false;
    }

    output.compiled_ = std::move(compiled);
    output.options_ = options;
    output.stats_.sourceInstructions = output.compiled_->instructions.size();
    output.stats_.optimizedFastOperations = output.compiled_->fastOperations.size();
    output.stats_.elidedInstructions = output.compiled_->elidedInstructionCount;
    output.stats_.foldedInstructions = output.compiled_->foldedInstructionCount;
    output.stats_.executionPlanCacheHit = cacheHit;

    // Auxiliary fast paths are opportunistic. Failure to construct one never
    // makes otherwise-valid XIR unexecutable; the stable replicated path remains.
    if (options.enableCanonicalAOT) {
        std::string localDiagnostic;
        if (buildXECCanonicalKernelPlan(
                *output.compiled_, output.canonical_, localDiagnostic) &&
            buildXECCanonicalAOTPlan(
                *output.compiled_, output.canonical_, output.canonicalAOT_,
                localDiagnostic)) {
            output.stats_.canonicalCoveredOperations = output.canonicalAOT_.coveredOperations;
            output.stats_.canonicalEnabledRegions = output.canonicalAOT_.enabledRegions;
        } else {
            output.canonical_ = {};
            output.canonicalAOT_ = {};
        }
    }

    if (options.enableDispatchlessWaves) {
        std::string localDiagnostic;
        if (buildXECWaveKernelPlan(*output.compiled_, output.wave_, localDiagnostic)) {
            output.stats_.waveGroupedOperations = output.wave_.groupedOperations;
            output.stats_.waveSIMDPairOperations = output.wave_.simdPairOperations;
            output.stats_.maximumParallelWidth = output.wave_.maximumParallelWidth;
        } else {
            output.wave_ = {};
        }
    }

    return true;
}

XECExecutionResult XECExecutionEngine::execute(
    const XECPreparedProgram& prepared,
    std::span<std::byte> memory,
    XECMachineState& state,
    uint64_t instructionBudget,
    XECPreparedExecutionTelemetry* telemetry) const {
    if (telemetry)
        *telemetry = {};
    if (!prepared.valid()) {
        return {
            .status = XECStatus::BackendFailure,
            .steps = state.steps,
            .diagnostic = "attempted to execute an invalid XEC prepared program",
        };
    }

    const XECCompiledProgram& program = *prepared.compiled();
    XECReplicatedCPUExecutor replicated;
    XECDispatchlessCPUExecutor dispatchless;
    XECCanonicalAOTCPUExecutor canonical;

    if (instructionBudget == 0) {
        return {
            .status = static_cast<XECStatus>(state.status),
            .steps = state.steps,
            .diagnostic = {},
        };
    }
    if (state.status != static_cast<uint32_t>(XECStatus::Running))
        return replicated.execute(program, memory, state, instructionBudget);

    uint64_t consumed = 0;
    while (consumed < instructionBudget &&
           state.status == static_cast<uint32_t>(XECStatus::Running)) {
        if (state.programCounter >= program.instructions.size()) {
            const uint64_t beforeSteps = state.steps;
            const auto result = replicated.execute(
                program, memory, state, instructionBudget - consumed);
            const uint64_t executed = state.steps - beforeSteps;
            if (telemetry) {
                telemetry->replicatedInstructions += executed;
                telemetry->fallbackInstructions += executed;
                if (executed != 0) {
                    ++telemetry->replicatedEntries;
                    ++telemetry->fallbackSegments;
                }
                finalizeTelemetry(telemetry);
            }
            return result;
        }

        const size_t pc = static_cast<size_t>(state.programCounter);
        const uint64_t remaining = instructionBudget - consumed;
        uint32_t canonicalRegionIndex = 0;
        if (canonicalRegionAtPC(prepared, pc, canonicalRegionIndex)) {
            const auto& region = program.regions[canonicalRegionIndex];
            if (remaining >= region.instructionCount) {
                const uint64_t beforeSteps = state.steps;
                const auto result = canonical.execute(
                    program, prepared.canonicalPlan(), prepared.canonicalAOTPlan(),
                    memory, state, region.instructionCount);
                const uint64_t executed = state.steps - beforeSteps;
                consumed += executed;
                if (telemetry) {
                    telemetry->canonicalInstructions += executed;
                    ++telemetry->canonicalEntries;
                }
                if (result.status != XECStatus::BudgetExhausted || executed == 0) {
                    finalizeTelemetry(telemetry);
                    return result;
                }
                if (consumed == instructionBudget) {
                    finalizeTelemetry(telemetry);
                    return result;
                }
                state.status = static_cast<uint32_t>(XECStatus::Running);
                continue;
            }
        }

        // Dispatchless execution is deliberately confined to one proven region
        // so telemetry never attributes the executor's internal replicated
        // fallback to the dispatchless tier.
        uint32_t dispatchlessRegionIndex = 0;
        const bool useDispatchless =
            dispatchlessRegionAtPC(prepared, pc, dispatchlessRegionIndex) &&
            remaining >= program.regions[dispatchlessRegionIndex].instructionCount;

        uint64_t slice = remaining;
        if (useDispatchless) {
            slice = program.regions[dispatchlessRegionIndex].instructionCount;
        } else {
            const size_t nextCanonical = nextCanonicalStart(prepared, pc + 1);
            if (nextCanonical > pc && nextCanonical < program.instructions.size())
                slice = std::min<uint64_t>(slice, nextCanonical - pc);
            if (prepared.options_.fallbackSliceInstructions != 0)
                slice = std::min<uint64_t>(slice, prepared.options_.fallbackSliceInstructions);
            slice = std::max<uint64_t>(slice, 1);
        }

        const uint64_t beforeSteps = state.steps;
        XECExecutionResult result;
        if (useDispatchless) {
            result = dispatchless.execute(
                program, prepared.wavePlan(), memory, state, slice);
        } else {
            result = replicated.execute(program, memory, state, slice);
        }
        const uint64_t executed = state.steps - beforeSteps;
        consumed += executed;
        if (telemetry) {
            telemetry->fallbackInstructions += executed;
            if (executed != 0) {
                ++telemetry->fallbackSegments;
                if (useDispatchless) {
                    telemetry->dispatchlessInstructions += executed;
                    ++telemetry->dispatchlessEntries;
                } else {
                    telemetry->replicatedInstructions += executed;
                    ++telemetry->replicatedEntries;
                }
            }
        }
        if (result.status != XECStatus::BudgetExhausted || executed == 0) {
            finalizeTelemetry(telemetry);
            return result;
        }
        if (consumed == instructionBudget) {
            finalizeTelemetry(telemetry);
            return result;
        }
        state.status = static_cast<uint32_t>(XECStatus::Running);
    }

    if (state.status == static_cast<uint32_t>(XECStatus::Running))
        state.status = static_cast<uint32_t>(XECStatus::BudgetExhausted);
    finalizeTelemetry(telemetry);
    return {
        .status = static_cast<XECStatus>(state.status),
        .steps = state.steps,
        .diagnostic = {},
    };
}

void XECExecutionEngine::clear() {
    planCache_.clear();
}

}  // namespace mosaic::exec
