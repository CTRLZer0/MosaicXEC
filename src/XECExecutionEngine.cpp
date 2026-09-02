/*
 * MosaicXEC — prepared-program execution facade
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECExecutionEngine.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

#include <mosaic/exec/XECDispatchlessExecutor.h>
#include <mosaic/exec/XECReplicatedExecutor.h>

namespace mosaic::exec {
namespace {

inline constexpr uint32_t kMaximumResidentTraceRegisters = 4;

[[nodiscard]] uint32_t countBits(uint32_t value) noexcept {
    uint32_t count = 0;
    while (value != 0) {
        value &= value - 1U;
        ++count;
    }
    return count;
}

struct ResidentRegisterCache {
    uint32_t mask = 0;
    std::array<uint8_t, kMaximumResidentTraceRegisters> registers{};
    std::array<uint64_t, kMaximumResidentTraceRegisters> values{};
    std::array<bool, kMaximumResidentTraceRegisters> dirty{};
    uint32_t count = 0;

    ResidentRegisterCache(uint32_t requestedMask, const XECMachineState& state) noexcept
        : mask(requestedMask) {
        for (uint32_t reg = 0; reg < 32 && count < registers.size(); ++reg) {
            if ((mask & (uint32_t{1} << reg)) == 0)
                continue;
            registers[count] = static_cast<uint8_t>(reg);
            values[count] = state.registers[reg];
            ++count;
        }
        if (countBits(mask) != count) {
            mask = 0;
            count = 0;
        }
    }

    [[nodiscard]] int indexOf(uint32_t reg) const noexcept {
        for (uint32_t index = 0; index < count; ++index) {
            if (registers[index] == reg)
                return static_cast<int>(index);
        }
        return -1;
    }

    [[nodiscard]] uint64_t read(uint32_t reg, const XECMachineState& state) const noexcept {
        const int index = indexOf(reg);
        return index >= 0 ? values[static_cast<size_t>(index)] : state.registers[reg];
    }

    void write(uint32_t reg, uint64_t value, XECMachineState& state) noexcept {
        const int index = indexOf(reg);
        if (index >= 0) {
            values[static_cast<size_t>(index)] = value;
            dirty[static_cast<size_t>(index)] = true;
        } else {
            state.registers[reg] = value;
        }
    }

    [[nodiscard]] bool flush(XECMachineState& state) noexcept {
        bool wrote = false;
        for (uint32_t index = 0; index < count; ++index) {
            if (!dirty[index])
                continue;
            state.registers[registers[index]] = values[index];
            dirty[index] = false;
            wrote = true;
        }
        return wrote;
    }

    void reload(const XECMachineState& state) noexcept {
        for (uint32_t index = 0; index < count; ++index) {
            values[index] = state.registers[registers[index]];
            dirty[index] = false;
        }
    }
};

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
                             XECMachineState& state,
                             ResidentRegisterCache& resident) noexcept {
    const size_t pc = segment.startPC;
    if (segment.instructionCount == 1 &&
        program.instructions[pc].opcode == static_cast<uint32_t>(XIROpcode::Halt)) {
        state.programCounter = pc + 1U;
        ++state.steps;
        state.status = static_cast<uint32_t>(XECStatus::Halted);
        return;
    }

    const auto& load = program.instructions[pc];
    const auto& binary = program.instructions[pc + 1U];
    const auto& store = program.instructions[pc + 2U];
    const auto& compare = program.instructions[pc + 3U];
    const auto& branch = program.instructions[pc + 4U];

    uint64_t loadAddress = 0;
    if (!checkedAddress(resident.read(load.source0, state), load.immediate,
                        memory.size(), loadAddress)) {
        state.programCounter = pc + 1U;
        ++state.steps;
        state.status = static_cast<uint32_t>(XECStatus::InvalidMemoryAccess);
        return;
    }

    uint64_t loaded = 0;
    std::memcpy(&loaded, memory.data() + static_cast<size_t>(loadAddress), sizeof(loaded));
    resident.write(load.destination, loaded, state);
    const uint64_t binaryValue = executePreparedBinary(
        static_cast<XIROpcode>(binary.opcode),
        resident.read(binary.source0, state), resident.read(binary.source1, state));
    resident.write(binary.destination, binaryValue, state);

    uint64_t storeAddress = 0;
    if (!checkedAddress(resident.read(store.source0, state), store.immediate,
                        memory.size(), storeAddress)) {
        state.programCounter = pc + 3U;
        state.steps += 3U;
        state.status = static_cast<uint32_t>(XECStatus::InvalidMemoryAccess);
        return;
    }
    const uint64_t stored = resident.read(store.source1, state);
    std::memcpy(memory.data() + static_cast<size_t>(storeAddress), &stored, sizeof(stored));

    state.predicate = resident.read(compare.source0, state) ==
                      resident.read(compare.source1, state) ? 1U : 0U;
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

        if (options.enableTraceRegisterResidency) {
            uint32_t residentMask = 0;
            for (const auto& segment : output.traceSegments_) {
                if (segment.kind != XECPreparedTraceSegmentKind::CanonicalAOT ||
                    segment.regionIndex >= output.canonical_.regions.size())
                    continue;
                const auto& region = output.canonical_.regions[segment.regionIndex];
                const uint32_t liveSlots = region.liveInSlotMask | region.liveOutSlotMask;
                for (uint32_t slot = 0; slot < region.slotCount; ++slot) {
                    if ((liveSlots & (uint32_t{1} << slot)) == 0)
                        continue;
                    const uint8_t reg = region.slotToRegister[slot];
                    if (reg < 32)
                        residentMask |= uint32_t{1} << reg;
                }
            }
            if (countBits(residentMask) <= kMaximumResidentTraceRegisters) {
                output.traceResidentRegisterMask_ = residentMask;
                output.stats_.traceResidentRegisterMask = residentMask;
            }
        }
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

    ResidentRegisterCache resident(prepared.traceResidentRegisterMask_, state);
    if (telemetry)
        telemetry->residentRegisterMask = resident.mask;
    const auto flushResident = [&]() noexcept {
        if (resident.flush(state) && telemetry)
            ++telemetry->residentFlushes;
    };

    uint64_t consumed = 0;
    while (consumed < instructionBudget &&
           state.status == static_cast<uint32_t>(XECStatus::Running)) {
        if (state.programCounter >= program.instructions.size()) {
            flushResident();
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
        const uint32_t token = pc < prepared.traceSegmentByPC_.size()
            ? prepared.traceSegmentByPC_[pc] : 0;

        if (token != 0 && token <= prepared.traceSegments_.size()) {
            const auto& segment = prepared.traceSegments_[token - 1U];
            if (segment.startPC == pc && remaining >= segment.instructionCount) {
                if (segment.kind == XECPreparedTraceSegmentKind::CanonicalAOT) {
                    const auto& canonicalRegion =
                        prepared.canonicalPlan().regions[segment.regionIndex];
                    const uint8_t r0 = canonicalRegion.slotToRegister[0];
                    const uint8_t r1 = canonicalRegion.slotToRegister[1];
                    bool executedCanonical = false;
                    if (resident.mask != 0 &&
                        (resident.mask & (uint32_t{1} << r0)) != 0 &&
                        (resident.mask & (uint32_t{1} << r1)) != 0) {
                        uint64_t s0 = resident.read(r0, state);
                        uint64_t s1 = resident.read(r1, state);
                        if (canonical.executeRegionValues(
                                program, prepared.canonicalPlan(), prepared.canonicalAOTPlan(),
                                segment.regionIndex, s0, s1)) {
                            resident.write(r0, s0, state);
                            resident.write(r1, s1, state);
                            state.programCounter = static_cast<uint64_t>(segment.startPC) +
                                                   segment.instructionCount;
                            state.steps += segment.instructionCount;
                            executedCanonical = true;
                        }
                    } else {
                        executedCanonical = canonical.executeRegion(
                            program, prepared.canonicalPlan(), prepared.canonicalAOTPlan(),
                            segment.regionIndex, state);
                    }
                    if (executedCanonical) {
                        consumed += segment.instructionCount;
                        if (telemetry) {
                            telemetry->canonicalInstructions += segment.instructionCount;
                            ++telemetry->canonicalEntries;
                        }
                        continue;
                    }
                } else if (segment.kind == XECPreparedTraceSegmentKind::TraceFast) {
                    const uint64_t beforeSteps = state.steps;
                    executeTraceFastSegment(program, segment, memory, state, resident);
                    const uint64_t executed = state.steps - beforeSteps;
                    consumed += executed;
                    if (telemetry && executed != 0) {
                        telemetry->traceFastInstructions += executed;
                        ++telemetry->traceFastEntries;
                    }
                    if (state.status != static_cast<uint32_t>(XECStatus::Running) ||
                        executed == 0) {
                        flushResident();
                        finalizeTelemetry(telemetry);
                        return {
                            .status = static_cast<XECStatus>(state.status),
                            .steps = state.steps,
                            .diagnostic = {},
                        };
                    }
                    continue;
                } else {
                    flushResident();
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
                    resident.reload(state);
                    continue;
                }
            }
        }

        flushResident();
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
        resident.reload(state);
    }

    flushResident();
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
