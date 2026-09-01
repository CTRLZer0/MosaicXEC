/*
 * MosaicXEC — canonical AOT-kernel planning
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECCanonicalKernelPlan.h>

#include <algorithm>
#include <array>
#include <exception>

namespace mosaic::exec {
namespace {

constexpr uint64_t kFNVOffset = 1469598103934665603ULL;
constexpr uint64_t kFNVPrime = 1099511628211ULL;

void hashByte(uint64_t& hash, uint8_t value) noexcept {
    hash ^= value;
    hash *= kFNVPrime;
}

void hashU32(uint64_t& hash, uint32_t value) noexcept {
    for (uint32_t shift = 0; shift < 32; shift += 8)
        hashByte(hash, static_cast<uint8_t>((value >> shift) & 0xffU));
}

struct SlotBuilder {
    std::array<uint8_t, 32> registerToSlot{};
    std::array<uint8_t, 32> slotToRegister{};
    uint8_t slotCount = 0;

    SlotBuilder() noexcept {
        registerToSlot.fill(kXECInvalidCanonicalSlot);
        slotToRegister.fill(kXECInvalidCanonicalSlot);
    }

    [[nodiscard]] uint8_t slot(uint8_t reg) noexcept {
        uint8_t& current = registerToSlot[reg];
        if (current != kXECInvalidCanonicalSlot)
            return current;
        current = slotCount;
        slotToRegister[slotCount] = reg;
        ++slotCount;
        return current;
    }

    [[nodiscard]] uint32_t translateMask(uint32_t registerMask) const noexcept {
        uint32_t slotMask = 0;
        for (uint32_t reg = 0; reg < 32; ++reg) {
            const uint32_t bit = uint32_t{1} << reg;
            if ((registerMask & bit) == 0)
                continue;
            const uint8_t mapped = registerToSlot[reg];
            if (mapped != kXECInvalidCanonicalSlot)
                slotMask |= uint32_t{1} << mapped;
        }
        return slotMask;
    }
};

[[nodiscard]] bool canonicalizeOperation(const XECFastOperation& source,
                                         SlotBuilder& slots,
                                         XECFastOperation& output,
                                         uint32_t& writtenRegisterMask,
                                         std::string& diagnostic) {
    output = source;
    const auto opcode = static_cast<XIROpcode>(source.opcode);
    const auto destination = [&]() {
        writtenRegisterMask |= uint32_t{1} << source.destination;
        output.destination = slots.slot(source.destination);
    };

    switch (opcode) {
        case XIROpcode::Nop:
            output.destination = 0;
            output.source0 = 0;
            output.source1 = 0;
            return true;
        case XIROpcode::MoveImmediate:
            output.source0 = 0;
            output.source1 = 0;
            destination();
            return true;
        case XIROpcode::Move:
            output.source0 = slots.slot(source.source0);
            output.source1 = 0;
            destination();
            return true;
        case XIROpcode::Add:
        case XIROpcode::Subtract:
        case XIROpcode::BitAnd:
        case XIROpcode::BitOr:
        case XIROpcode::BitXor:
        case XIROpcode::ShiftLeft:
        case XIROpcode::ShiftRight:
            // Source-first assignment makes the canonical identity independent
            // of concrete register numbering while preserving operand roles.
            output.source0 = slots.slot(source.source0);
            output.source1 = slots.slot(source.source1);
            destination();
            return true;
        case XIROpcode::Load64:
        case XIROpcode::Store64:
        case XIROpcode::CompareEqual:
        case XIROpcode::BranchIf:
        case XIROpcode::Halt:
            diagnostic = "canonical AOT-kernel planning accepts optimized pure regions only";
            return false;
    }
    diagnostic = "canonical AOT-kernel planning encountered an unknown opcode";
    return false;
}

void hashCanonicalOperation(uint64_t& hash,
                            const XECFastOperation& operation) noexcept {
    hashByte(hash, operation.opcode);
    hashByte(hash, operation.destination);
    hashByte(hash, operation.source0);
    hashByte(hash, operation.source1);
    // Immediate *values* are runtime operand data. Excluding them lets regions
    // with identical topology share one signed kernel implementation.
}

}  // namespace

bool buildXECCanonicalKernelPlan(const XECCompiledProgram& program,
                                 XECCanonicalKernelPlan& output,
                                 std::string& diagnostic) {
    output = {};
    diagnostic.clear();
    output.executionPlanIdentity = program.executionPlanIdentity;

    try {
        output.regions.resize(program.regions.size());
        output.canonicalOperations.reserve(program.fastOperations.size());

        for (size_t regionIndex = 0; regionIndex < program.regions.size(); ++regionIndex) {
            const auto& sourceRegion = program.regions[regionIndex];
            auto& region = output.regions[regionIndex];
            region.slotToRegister.fill(kXECInvalidCanonicalSlot);
            if (sourceRegion.constant || sourceRegion.operationCount == 0)
                continue;
            if (sourceRegion.operationOffset > program.fastOperations.size() ||
                sourceRegion.operationCount >
                    program.fastOperations.size() - sourceRegion.operationOffset) {
                diagnostic = "canonical region references operations outside the compiled program";
                output = {};
                return false;
            }

            SlotBuilder slots;
            uint32_t writtenRegisterMask = 0;
            uint64_t structuralHash = kFNVOffset;
            region.operationOffset = static_cast<uint32_t>(output.canonicalOperations.size());
            region.operationCount = sourceRegion.operationCount;

            for (uint32_t operationIndex = 0;
                 operationIndex < sourceRegion.operationCount;
                 ++operationIndex) {
                XECFastOperation canonical;
                if (!canonicalizeOperation(
                        program.fastOperations[sourceRegion.operationOffset + operationIndex],
                        slots, canonical, writtenRegisterMask, diagnostic)) {
                    output = {};
                    return false;
                }
                hashCanonicalOperation(structuralHash, canonical);
                output.canonicalOperations.push_back(canonical);
            }

            region.slotCount = slots.slotCount;
            region.slotToRegister = slots.slotToRegister;
            region.liveInSlotMask = slots.translateMask(sourceRegion.liveInRegisterMask);
            region.writtenSlotMask = slots.translateMask(writtenRegisterMask);
            region.liveOutSlotMask = slots.translateMask(
                sourceRegion.liveOutRegisterMask & writtenRegisterMask);
            hashByte(structuralHash, region.slotCount);
            hashU32(structuralHash, region.liveInSlotMask);
            hashU32(structuralHash, region.liveOutSlotMask);
            region.structuralHash = structuralHash;
            region.enabled = true;
        }
    } catch (const std::exception&) {
        diagnostic = "failed to allocate canonical AOT-kernel plan";
        output = {};
        return false;
    }

    return true;
}

}  // namespace mosaic::exec
