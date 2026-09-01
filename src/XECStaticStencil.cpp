/*
 * MosaicXEC — static AOT execution stencils
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECStaticStencil.h>

#include <array>
#include <limits>
#include <utility>

#include <mosaic/exec/XECRegionResultCache.h>

namespace mosaic::exec {
namespace {

enum class StencilALU : uint8_t {
    Add = 0,
    Subtract,
    BitAnd,
    BitOr,
    BitXor,
    ShiftLeft,
    ShiftRight,
    Nop,
};

using StencilFn = void (*)(const XECFastOperation*, uint64_t*) noexcept;

[[nodiscard]] constexpr uint8_t stencilCode(XIROpcode opcode) noexcept {
    switch (opcode) {
        case XIROpcode::Add: return static_cast<uint8_t>(StencilALU::Add);
        case XIROpcode::Subtract: return static_cast<uint8_t>(StencilALU::Subtract);
        case XIROpcode::BitAnd: return static_cast<uint8_t>(StencilALU::BitAnd);
        case XIROpcode::BitOr: return static_cast<uint8_t>(StencilALU::BitOr);
        case XIROpcode::BitXor: return static_cast<uint8_t>(StencilALU::BitXor);
        case XIROpcode::ShiftLeft: return static_cast<uint8_t>(StencilALU::ShiftLeft);
        case XIROpcode::ShiftRight: return static_cast<uint8_t>(StencilALU::ShiftRight);
        default: return static_cast<uint8_t>(StencilALU::Nop);
    }
}

[[nodiscard]] constexpr bool stencilizable(XIROpcode opcode) noexcept {
    return stencilCode(opcode) != static_cast<uint8_t>(StencilALU::Nop);
}

template <StencilALU Opcode>
inline void applyStencilALU(const XECFastOperation& operation,
                            uint64_t* registers) noexcept {
    if constexpr (Opcode == StencilALU::Add) {
        registers[operation.destination] =
            registers[operation.source0] + registers[operation.source1];
    } else if constexpr (Opcode == StencilALU::Subtract) {
        registers[operation.destination] =
            registers[operation.source0] - registers[operation.source1];
    } else if constexpr (Opcode == StencilALU::BitAnd) {
        registers[operation.destination] =
            registers[operation.source0] & registers[operation.source1];
    } else if constexpr (Opcode == StencilALU::BitOr) {
        registers[operation.destination] =
            registers[operation.source0] | registers[operation.source1];
    } else if constexpr (Opcode == StencilALU::BitXor) {
        registers[operation.destination] =
            registers[operation.source0] ^ registers[operation.source1];
    } else if constexpr (Opcode == StencilALU::ShiftLeft) {
        registers[operation.destination] =
            registers[operation.source0] << (registers[operation.source1] & 63U);
    } else if constexpr (Opcode == StencilALU::ShiftRight) {
        registers[operation.destination] =
            registers[operation.source0] >> (registers[operation.source1] & 63U);
    } else {
        (void)operation;
        (void)registers;
    }
}

template <size_t Index>
void executeStencil(const XECFastOperation* operations,
                    uint64_t* registers) noexcept {
    constexpr auto a = static_cast<StencilALU>(Index & 7U);
    constexpr auto b = static_cast<StencilALU>((Index >> 3U) & 7U);
    constexpr auto c = static_cast<StencilALU>((Index >> 6U) & 7U);
    if constexpr (a != StencilALU::Nop)
        applyStencilALU<a>(operations[0], registers);
    if constexpr (b != StencilALU::Nop)
        applyStencilALU<b>(operations[1], registers);
    if constexpr (c != StencilALU::Nop)
        applyStencilALU<c>(operations[2], registers);
}

template <size_t... Index>
[[nodiscard]] constexpr std::array<StencilFn, sizeof...(Index)> makeStencilTable(
    std::index_sequence<Index...>) noexcept {
    return {&executeStencil<Index>...};
}

constexpr auto kStencilTable = makeStencilTable(
    std::make_index_sequence<kXECStaticStencilCatalogSize>{});

[[nodiscard]] uint16_t encodeStencil(
    const XECFastOperation* operations,
    uint8_t count) noexcept {
    constexpr uint8_t nop = static_cast<uint8_t>(StencilALU::Nop);
    uint16_t id = nop | (static_cast<uint16_t>(nop) << 3U) |
                  (static_cast<uint16_t>(nop) << 6U);
    if (count > 0) {
        id &= static_cast<uint16_t>(~0x0007U);
        id |= stencilCode(static_cast<XIROpcode>(operations[0].opcode));
    }
    if (count > 1) {
        id &= static_cast<uint16_t>(~0x0038U);
        id |= static_cast<uint16_t>(
            stencilCode(static_cast<XIROpcode>(operations[1].opcode))) << 3U;
    }
    if (count > 2) {
        id &= static_cast<uint16_t>(~0x01c0U);
        id |= static_cast<uint16_t>(
            stencilCode(static_cast<XIROpcode>(operations[2].opcode))) << 6U;
    }
    return id;
}

void executeStencilRegion(const XECCompiledProgram& program,
                          const XECStaticStencilPlan& stencils,
                          const XECCompiledRegion& region,
                          const XECStaticStencilRegion& stencilRegion,
                          XECMachineState& state) noexcept {
    const auto* chunk = stencils.chunks.data() + stencilRegion.chunkOffset;
    const auto* const end = chunk + stencilRegion.chunkCount;
    for (; chunk != end; ++chunk) {
        kStencilTable[chunk->stencilId](
            program.fastOperations.data() + chunk->operationOffset,
            state.registers);
    }
    state.programCounter = static_cast<uint64_t>(region.startPC) + region.instructionCount;
    state.steps += region.instructionCount;
}

}  // namespace

bool buildXECStaticStencilPlan(const XECCompiledProgram& program,
                               XECStaticStencilPlan& plan,
                               std::string& diagnostic) {
    plan = {};
    diagnostic.clear();
    if (program.empty() || program.executionPlanIdentity == 0) {
        diagnostic = "static stencil planning requires a prepared immutable execution plan";
        return false;
    }

    try {
        plan.executionPlanIdentity = program.executionPlanIdentity;
        plan.regions.resize(program.regions.size());

        for (size_t regionIndex = 0; regionIndex < program.regions.size(); ++regionIndex) {
            const auto& region = program.regions[regionIndex];
            if (region.constant) continue;
            if (region.operationOffset > program.fastOperations.size() ||
                region.operationCount > program.fastOperations.size() - region.operationOffset) {
                diagnostic = "static stencil region operation range is invalid";
                plan = {};
                return false;
            }

            bool supported = true;
            for (uint32_t offset = 0; offset < region.operationCount; ++offset) {
                const auto opcode = static_cast<XIROpcode>(
                    program.fastOperations[region.operationOffset + offset].opcode);
                if (!stencilizable(opcode)) {
                    supported = false;
                    break;
                }
            }
            if (!supported) continue;

            auto& stencilRegion = plan.regions[regionIndex];
            if (plan.chunks.size() > std::numeric_limits<uint32_t>::max()) {
                diagnostic = "static stencil chunk offset exceeds 32-bit format";
                plan = {};
                return false;
            }
            stencilRegion.chunkOffset = static_cast<uint32_t>(plan.chunks.size());
            stencilRegion.enabled = true;

            uint32_t localOffset = 0;
            while (localOffset < region.operationCount) {
                const uint8_t count = static_cast<uint8_t>(std::min<uint32_t>(
                    kXECStaticStencilWidth, region.operationCount - localOffset));
                const uint32_t operationOffset = region.operationOffset + localOffset;
                const uint16_t stencilId = encodeStencil(
                    program.fastOperations.data() + operationOffset, count);
                plan.chunks.push_back({
                    .operationOffset = operationOffset,
                    .stencilId = stencilId,
                    .operationCount = count,
                });
                localOffset += count;
            }

            const size_t chunkCount = plan.chunks.size() - stencilRegion.chunkOffset;
            if (chunkCount > std::numeric_limits<uint32_t>::max()) {
                diagnostic = "static stencil region chunk count exceeds 32-bit format";
                plan = {};
                return false;
            }
            stencilRegion.chunkCount = static_cast<uint32_t>(chunkCount);
            plan.coveredXIRInstructions += region.instructionCount;
            plan.coveredFastOperations += region.operationCount;
        }
        return true;
    } catch (...) {
        diagnostic = "allocation failure while building static XEC stencil plan";
        plan = {};
        return false;
    }
}

XECExecutionResult XECStaticStencilExecutor::execute(
    const XECCompiledProgram& program,
    const XECStaticStencilPlan& stencils,
    std::span<std::byte> memory,
    XECMachineState& state,
    uint64_t instructionBudget,
    XECRegionResultCache* resultCache) const {
    XECCPUExecutor baseline;
    if (program.empty() || program.executionPlanIdentity == 0 ||
        stencils.executionPlanIdentity != program.executionPlanIdentity ||
        stencils.regions.size() != program.regions.size() ||
        program.regionByPC.size() != program.instructions.size()) {
        return baseline.execute(program, memory, state, instructionBudget);
    }
    if (state.status != static_cast<uint32_t>(XECStatus::Running))
        return baseline.execute(program, memory, state, instructionBudget);

    uint64_t consumed = 0;
    while (consumed < instructionBudget &&
           state.status == static_cast<uint32_t>(XECStatus::Running)) {
        if (state.programCounter >= program.instructions.size())
            return baseline.execute(program, memory, state, instructionBudget - consumed);

        const size_t pc = static_cast<size_t>(state.programCounter);
        const uint32_t token = program.regionByPC[pc];
        const uint64_t remaining = instructionBudget - consumed;
        if (token != 0 && token <= program.regions.size()) {
            const auto& region = program.regions[token - 1];
            const auto& stencilRegion = stencils.regions[token - 1];
            if (stencilRegion.enabled && region.startPC == pc &&
                region.instructionCount != 0 && remaining >= region.instructionCount) {
                XECMachineState before{};
                const bool cacheEligible = resultCache != nullptr &&
                    resultCache->eligible(region);
                if (cacheEligible) {
                    if (resultCache->tryApply(
                            program.executionPlanIdentity, token, region, state)) {
                        state.programCounter = static_cast<uint64_t>(region.startPC) +
                                               region.instructionCount;
                        state.steps += region.instructionCount;
                        consumed += region.instructionCount;
                        continue;
                    }
                    before = state;
                }

                executeStencilRegion(program, stencils, region, stencilRegion, state);
                if (cacheEligible) {
                    resultCache->record(
                        program.executionPlanIdentity, token, region, before, state);
                }
                consumed += region.instructionCount;
                continue;
            }
        }

        return baseline.execute(program, memory, state, remaining);
    }

    if (state.status == static_cast<uint32_t>(XECStatus::Running))
        state.status = static_cast<uint32_t>(XECStatus::BudgetExhausted);
    return {
        .status = static_cast<XECStatus>(state.status),
        .steps = state.steps,
        .diagnostic = {},
    };
}

}  // namespace mosaic::exec
