/*
 * MosaicXEC — prepared-program execution facade
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECExecutionEngine.h>

#include <algorithm>
#include <cstring>
#include <limits>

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
    if (!program || !prepared.options().enableDispatchlessWaves ||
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

[[nodiscard]] uint32_t traceFastLengthAtPC(
    const XECCompiledProgram& program,
    size_t pc) noexcept {
    if (pc >= program.instructions.size())
        return 0;
    if (program.instructions[pc].opcode == static_cast<uint32_t>(XIROpcode::Halt))
        return 1;
    if (pc + 4 >= program.instructions.size() ||
        pc >= program.dispatchByPC.size() || pc + 3 >= program.dispatchByPC.size())
        return 0;
    if (program.dispatchByPC[pc] != XECDispatchKind::LoadBinaryStore ||
        program.dispatchByPC[pc + 3] != XECDispatchKind::CompareBranch)
        return 0;
    if (program.instructions[pc].opcode != static_cast<uint32_t>(XIROpcode::Load64) ||
        program.instructions[pc + 2].opcode != static_cast<uint32_t>(XIROpcode::Store64) ||
        program.instructions[pc + 3].opcode != static_cast<uint32_t>(XIROpcode::CompareEqual) ||
        program.instructions[pc + 4].opcode != static_cast<uint32_t>(XIROpcode::BranchIf))
        return 0;
    return 5;
}

[[nodiscard]] bool checkedAddress(uint64_t base, uint64_t offset,
                                  size_t memorySize, uint64_t& address) noexcept {
    if (offset > std::numeric_limits<uint64_t>::max() - base)
        return false;
    address = base + offset;
    if (address > memorySize)
        return false;
    return memorySize - static_cast<size_t>(address) >= sizeof(uint64_t);
}

[[nodiscard]] uint64_t executePreparedBinary(XIROpcode opcode,
                                             uint64_t lhs,
                                             uint64_t rhs) noexcept {
    switch (opcode) {
        case XIROpcode::Add: return lhs + rhs;
        case XIROpcode::Subtract: return lhs - rhs;
        case XIROpcode::BitAnd: return lhs & rhs;
        case XIROpcode::BitOr: return lhs | rhs;
        case XIROpcode::BitXor: return lhs ^ rhs;
        case XIROpcode::ShiftLeft: return lhs << (rhs & 63U);
        case XIROpcode::ShiftRight: return lhs >> (rhs & 63U);
        default: return 0;
    }
}

void executeTraceFastSegment(const XECCompiledProgram& program,
                             const XECPreparedTraceSegment& segment,
                             std::span<std::byte> memory,
                             XECMachineState& state) noexcept {
    const size_t pc = segment.startPC;
    if (segment.instructionCount == 1 &&
        program.instructions[pc].opcode == static_cast<uint32_t>(XIROpcode::Halt)) {
        state.programCounter = pc + 1U;
        ++state.steps;
        state.status = static_cast<uint32_t>(XECStatus::Halted);
        return;
    }

    // The compiler already validated register indices/opcodes/branch targets and
    // admitted the LoadBinaryStore + CompareBranch pair. Keep state resident and
    // commit PC/steps once on the successful five-op path. Error exits reproduce
    // the baseline instruction-granularity state exactly.
    const auto& load = program.instructions[pc];
    const auto& binary = program.instructions[pc + 1U];
    const auto& store = program.instructions[pc + 2U];
    const auto& compare = program.instructions[pc + 3U];
    const auto& branch = program.instructions[pc + 4U];

    uint64_t loadAddress = 0;
    if (!checkedAddress(state.registers[load.source0], load.immediate,
                        memory.size(), loadAddress)) {
        state.programCounter = pc + 1U;
        ++state.steps;
        state.status = static_cast<uint32_t>(XECStatus::InvalidMemoryAccess);
        return;
    }

    uint64_t loaded = 0;
    std::memcpy(&loaded, memory.data() + static_cast<size_t>(loadAddress), sizeof(loaded));
    state.registers[load.destination] = loaded;
    state.registers[binary.destination] = executePreparedBinary(
        static_cast<XIROpcode>(binary.opcode),
        state.registers[binary.source0], state.registers[binary.source1]);

    uint64_t storeAddress = 0;
    if (!checkedAddress(state.registers[store.source0], store.immediate,
                        memory.size(), storeAddress)) {
        state.programCounter = pc + 3U;
        state.steps += 3U;
        state.status = static_cast<uint32_t>(XECStatus::InvalidMemoryAccess);
        return;
    }
    const uint64_t stored = state.registers[store.source1];
    std::memcpy(memory.data() + static_cast<size_t>(storeAddress), &stored, sizeof(stored));

    state.predicate = state.registers[compare.source0] == state.registers[compare.source1]
        ? 1U : 0U;
    state.programCounter = state.predicate != 0
        ? branch.immediate : static_cast<uint64_t>(pc + 5U);
    state.steps += 5U;
}

[[nodiscard]] bool preparedStartAtPC(const XECPreparedProgram& prepared,
                                     size_t pc) noexcept {
    const auto* program = prepared.compiled();
    if (!program || pc >= program->instructions.size())
        return false;
    uint32_t region = 0;
    if (canonicalRegionAtPC(prepared, pc, region))
        return true;
    if (prepared.options().enablePreparedTraceFastPath &&
        traceFastLengthAtPC(*program, pc) != 0)
        return true;
    return dispatchlessRegionAtPC(prepared, pc, region);
}

[[nodiscard]] size_t nextPreparedStart(const XECPreparedProgram& prepared,
                                       size_t afterPC) noexcept {
    const auto* program = prepared.compiled();
    if (!program || afterPC >= program->instructions.size())
        return program ? program->instructions.size() : 0;
    for (size_t pc = afterPC; pc < program->instructions.size(); ++pc) {
        if (preparedStartAtPC(prepared, pc))
            return pc;
    }
    return program->instructions.size();
}

void finalizeTelemetry(XECPreparedExecutionTelemetry* telemetry) noexcept {
    if (!telemetry)
        return;
    const uint32_t usedTiers =
        (telemetry->canonicalInstructions != 0 ? 1U : 0U) +
        (telemetry->traceFastInstructions != 0 ? 1U : 0U) +
        (telemetry->dispatchlessInstructions != 0 ? 1U : 0U) +
        (telemetry->replicatedInstructions != 0 ? 1U : 0U);
    if (usedTiers > 1) {
        telemetry->tier = XECPreparedExecutionTier::Hybrid;
    } else if (telemetry->canonicalInstructions != 0) {
        telemetry->tier = XECPreparedExecutionTier::CanonicalAOT;
    } else if (telemetry->traceFastInstructions != 0) {
        telemetry->tier = XECPreparedExecutionTier::TraceFast;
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

    // Materialize a compact control-plane trace once. Runtime execution then
    // performs an O(1) segment lookup instead of rediscovering tier boundaries
    // after every canonical exit.
    try {
        output.traceSegmentByPC_.assign(output.compiled_->instructions.size(), 0);
        for (size_t pc = 0; pc < output.compiled_->instructions.size();) {
            XECPreparedTraceSegment segment;
            segment.startPC = static_cast<uint32_t>(pc);
            uint32_t regionIndex = 0;
            if (canonicalRegionAtPC(output, pc, regionIndex)) {
                segment.kind = XECPreparedTraceSegmentKind::CanonicalAOT;
                segment.regionIndex = regionIndex;
                segment.instructionCount = output.compiled_->regions[regionIndex].instructionCount;
            } else if (options.enablePreparedTraceFastPath &&
                       traceFastLengthAtPC(*output.compiled_, pc) != 0) {
                segment.kind = XECPreparedTraceSegmentKind::TraceFast;
                segment.instructionCount = traceFastLengthAtPC(*output.compiled_, pc);
                output.stats_.traceFastInstructions += segment.instructionCount;
            } else if (dispatchlessRegionAtPC(output, pc, regionIndex)) {
                segment.kind = XECPreparedTraceSegmentKind::DispatchlessRegion;
                segment.regionIndex = regionIndex;
                segment.instructionCount = output.compiled_->regions[regionIndex].instructionCount;
            } else {
                segment.kind = XECPreparedTraceSegmentKind::ReplicatedSpan;
                const size_t start = pc;
                ++pc;
                while (pc < output.compiled_->instructions.size() &&
                       !preparedStartAtPC(output, pc) &&
                       (options.fallbackSliceInstructions == 0 ||
                        pc - start < options.fallbackSliceInstructions)) {
                    ++pc;
                }
                segment.instructionCount = static_cast<uint32_t>(pc - start);
                const uint32_t index = static_cast<uint32_t>(output.traceSegments_.size());
                output.traceSegmentByPC_[start] = index + 1U;
                output.traceSegments_.push_back(segment);
                continue;
            }

            const uint32_t index = static_cast<uint32_t>(output.traceSegments_.size());
            output.traceSegmentByPC_[pc] = index + 1U;
            output.traceSegments_.push_back(segment);
            pc += segment.instructionCount;
        }
        output.stats_.preparedTraceSegments =
            static_cast<uint32_t>(output.traceSegments_.size());
    } catch (...) {
        diagnostic = "failed to allocate prepared XEC trace plan";
        output = {};
        return false;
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
        uint32_t token = pc < prepared.traceSegmentByPC_.size()
            ? prepared.traceSegmentByPC_[pc] : 0;

        if (token != 0 && token <= prepared.traceSegments_.size()) {
            const auto& segment = prepared.traceSegments_[token - 1U];
            if (segment.startPC == pc && remaining >= segment.instructionCount) {
                if (segment.kind == XECPreparedTraceSegmentKind::CanonicalAOT) {
                    if (canonical.executeRegion(
                            program, prepared.canonicalPlan(), prepared.canonicalAOTPlan(),
                            segment.regionIndex, state)) {
                        consumed += segment.instructionCount;
                        if (telemetry) {
                            telemetry->canonicalInstructions += segment.instructionCount;
                            ++telemetry->canonicalEntries;
                        }
                        continue;
                    }
                } else if (segment.kind == XECPreparedTraceSegmentKind::TraceFast) {
                    const uint64_t beforeSteps = state.steps;
                    executeTraceFastSegment(program, segment, memory, state);
                    const uint64_t executed = state.steps - beforeSteps;
                    consumed += executed;
                    if (telemetry && executed != 0) {
                        telemetry->traceFastInstructions += executed;
                        ++telemetry->traceFastEntries;
                    }
                    if (state.status != static_cast<uint32_t>(XECStatus::Running) ||
                        executed == 0) {
                        finalizeTelemetry(telemetry);
                        return {
                            .status = static_cast<XECStatus>(state.status),
                            .steps = state.steps,
                            .diagnostic = {},
                        };
                    }
                    continue;
                } else {
                    const bool useDispatchless =
                        segment.kind == XECPreparedTraceSegmentKind::DispatchlessRegion;
                    const uint64_t beforeSteps = state.steps;
                    const auto result = useDispatchless
                        ? dispatchless.execute(
                              program, prepared.wavePlan(), memory, state,
                              segment.instructionCount)
                        : replicated.execute(
                              program, memory, state, segment.instructionCount);
                    const uint64_t executed = state.steps - beforeSteps;
                    consumed += executed;
                    if (telemetry && executed != 0) {
                        telemetry->fallbackInstructions += executed;
                        ++telemetry->fallbackSegments;
                        if (useDispatchless) {
                            telemetry->dispatchlessInstructions += executed;
                            ++telemetry->dispatchlessEntries;
                        } else {
                            telemetry->replicatedInstructions += executed;
                            ++telemetry->replicatedEntries;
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
                    continue;
                }
            }
        }

        // Partial budgets, side exits into unprepared interiors and any failed
        // specialized admission preserve the mature instruction-granularity path.
        uint64_t slice = remaining;
        const size_t nextPrepared = nextPreparedStart(prepared, pc + 1U);
        if (nextPrepared > pc && nextPrepared < program.instructions.size())
            slice = std::min<uint64_t>(slice, nextPrepared - pc);
        if (prepared.options().fallbackSliceInstructions != 0)
            slice = std::min<uint64_t>(slice, prepared.options().fallbackSliceInstructions);
        slice = std::max<uint64_t>(slice, 1U);

        const uint64_t beforeSteps = state.steps;
        const auto result = replicated.execute(program, memory, state, slice);
        const uint64_t executed = state.steps - beforeSteps;
        consumed += executed;
        if (telemetry && executed != 0) {
            telemetry->replicatedInstructions += executed;
            telemetry->fallbackInstructions += executed;
            ++telemetry->replicatedEntries;
            ++telemetry->fallbackSegments;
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
