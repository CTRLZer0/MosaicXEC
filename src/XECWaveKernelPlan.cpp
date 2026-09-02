/*
 * MosaicXEC — dataflow wave kernel plan
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECWaveKernelPlan.h>

#include <mosaic/exec/XIRDataflow.h>

#include <algorithm>
#include <array>
#include <exception>
#include <limits>
#include <vector>

namespace mosaic::exec {
namespace {

constexpr size_t kOpcodeCount = static_cast<size_t>(XIROpcode::Halt) + 1;

[[nodiscard]] bool simd64x2Eligible(XIROpcode opcode) noexcept {
    switch (opcode) {
        case XIROpcode::MoveImmediate:
        case XIROpcode::Move:
        case XIROpcode::Add:
        case XIROpcode::Subtract:
        case XIROpcode::BitAnd:
        case XIROpcode::BitOr:
        case XIROpcode::BitXor:
        case XIROpcode::ShiftLeft:
        case XIROpcode::ShiftRight:
            return true;
        case XIROpcode::Nop:
        case XIROpcode::Load64:
        case XIROpcode::Store64:
        case XIROpcode::CompareEqual:
        case XIROpcode::BranchIf:
        case XIROpcode::Halt:
            return false;
    }
    return false;
}

[[nodiscard]] XIRInstruction asXIR(const XECFastOperation& operation) noexcept {
    return {
        .opcode = operation.opcode,
        .destination = operation.destination,
        .source0 = operation.source0,
        .source1 = operation.source1,
        .immediate = operation.immediate,
    };
}

}  // namespace

bool buildXECWaveKernelPlan(const XECCompiledProgram& program,
                            XECWaveKernelPlan& output,
                            std::string& diagnostic) {
    output = {};
    diagnostic.clear();
    output.executionPlanIdentity = program.executionPlanIdentity;

    try {
        output.regions.resize(program.regions.size());
        for (size_t regionIndex = 0; regionIndex < program.regions.size(); ++regionIndex) {
            const auto& region = program.regions[regionIndex];
            auto& planned = output.regions[regionIndex];
            planned.operationCount = region.operationCount;
            if (region.constant || region.operationCount == 0)
                continue;
            if (region.operationOffset > program.fastOperations.size() ||
                region.operationCount > program.fastOperations.size() - region.operationOffset) {
                diagnostic = "wave kernel plan references fast operations outside the compiled program";
                output = {};
                return false;
            }

            std::vector<XIRInstruction> local;
            local.reserve(region.operationCount);
            for (uint32_t i = 0; i < region.operationCount; ++i)
                local.push_back(asXIR(program.fastOperations[region.operationOffset + i]));

            const auto dataflow = buildRegisterDataflowPlan(local);
            if (!dataflow.succeeded()) {
                diagnostic = dataflow.diagnostic.empty()
                    ? "failed to build dataflow for optimized pure region"
                    : dataflow.diagnostic;
                output = {};
                return false;
            }

            planned.groupOffset = static_cast<uint32_t>(output.groups.size());
            planned.maximumParallelWidth = static_cast<uint32_t>(
                std::min<size_t>(dataflow.plan.maximumParallelWidth,
                                 std::numeric_limits<uint32_t>::max()));
            output.maximumParallelWidth = std::max(
                output.maximumParallelWidth, planned.maximumParallelWidth);

            for (const auto& wave : dataflow.plan.waves) {
                std::array<std::vector<uint32_t>, kOpcodeCount> buckets;
                for (const uint32_t localIndex : wave.instructionIndices) {
                    if (localIndex >= local.size()) {
                        diagnostic = "dataflow wave contains an invalid optimized-operation index";
                        output = {};
                        return false;
                    }
                    const size_t opcode = local[localIndex].opcode;
                    if (opcode >= kOpcodeCount) {
                        diagnostic = "dataflow wave contains an unsupported optimized opcode";
                        output = {};
                        return false;
                    }
                    buckets[opcode].push_back(localIndex);
                }

                for (size_t opcodeIndex = 0; opcodeIndex < buckets.size(); ++opcodeIndex) {
                    auto& bucket = buckets[opcodeIndex];
                    if (bucket.empty())
                        continue;
                    const auto opcode = static_cast<XIROpcode>(opcodeIndex);
                    XECWaveKernelGroup group;
                    group.operationIndexOffset = static_cast<uint32_t>(output.operationIndices.size());
                    group.operationCount = static_cast<uint32_t>(bucket.size());
                    group.opcode = static_cast<uint8_t>(opcodeIndex);
                    group.simd64x2Eligible = simd64x2Eligible(opcode);
                    for (const uint32_t localIndex : bucket)
                        output.operationIndices.push_back(region.operationOffset + localIndex);
                    output.groups.push_back(group);
                    output.groupedOperations += bucket.size();
                    if (group.simd64x2Eligible) {
                        const uint32_t paired = group.operationCount & ~uint32_t{1};
                        planned.simdPairOperationCount += paired;
                        output.simdPairOperations += paired;
                    }
                }
            }

            planned.groupCount = static_cast<uint32_t>(output.groups.size()) - planned.groupOffset;
            planned.enabled = planned.groupCount != 0;
        }
    } catch (const std::exception&) {
        diagnostic = "failed to allocate dataflow wave kernel plan";
        output = {};
        return false;
    }

    return true;
}

}  // namespace mosaic::exec
