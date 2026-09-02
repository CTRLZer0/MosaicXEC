/* MosaicXEC canonical-kernel plan contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstdint>
#include <memory>
#include <string>

#include <mosaic/exec/XECCanonicalKernelPlan.h>
#include <mosaic/exec/XECExecutionPlanCache.h>

using namespace mosaic::exec;

namespace {
XIRInstruction op(XIROpcode code, uint32_t dst = 0, uint32_t s0 = 0,
                  uint32_t s1 = 0, uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), dst, s0, s1, imm};
}
}

int main() {
    // Same semantic topology, deliberately unrelated concrete register numbers.
    const std::array firstProgram = {
        op(XIROpcode::Add, 17, 4, 29),
        op(XIROpcode::BitXor, 9, 17, 4),
        op(XIROpcode::Subtract, 4, 9, 29),
        op(XIROpcode::BitAnd, 20, 4, 17),
    };
    const std::array secondProgram = {
        op(XIROpcode::Add, 2, 11, 6),
        op(XIROpcode::BitXor, 31, 2, 11),
        op(XIROpcode::Subtract, 11, 31, 6),
        op(XIROpcode::BitAnd, 7, 11, 2),
    };

    constexpr uint32_t firstLiveOut = uint32_t{1} << 20;
    constexpr uint32_t secondLiveOut = uint32_t{1} << 7;
    XECExecutionPlanCache cache;
    std::shared_ptr<const XECCompiledProgram> first;
    std::shared_ptr<const XECCompiledProgram> second;
    std::string diagnostic;
    bool hit = false;
    assert(cache.getOrCompile(
        firstProgram, first, hit, diagnostic,
        {.boundaryLiveRegisterMask = firstLiveOut}));
    assert(cache.getOrCompile(
        secondProgram, second, hit, diagnostic,
        {.boundaryLiveRegisterMask = secondLiveOut}));
    assert(first && second);

    XECCanonicalKernelPlan firstPlan;
    XECCanonicalKernelPlan secondPlan;
    assert(buildXECCanonicalKernelPlan(*first, firstPlan, diagnostic));
    assert(buildXECCanonicalKernelPlan(*second, secondPlan, diagnostic));
    assert(firstPlan.regions.size() == 1);
    assert(secondPlan.regions.size() == 1);
    const auto& a = firstPlan.regions[0];
    const auto& b = secondPlan.regions[0];
    assert(a.enabled && b.enabled);
    assert(a.structuralHash == b.structuralHash);
    assert(a.slotCount == b.slotCount);
    assert(a.liveInSlotMask == b.liveInSlotMask);
    assert(a.liveOutSlotMask == b.liveOutSlotMask);
    assert(a.operationCount == b.operationCount);

    for (uint32_t i = 0; i < a.operationCount; ++i) {
        const auto& left = firstPlan.canonicalOperations[a.operationOffset + i];
        const auto& right = secondPlan.canonicalOperations[b.operationOffset + i];
        assert(left.opcode == right.opcode);
        assert(left.destination == right.destination);
        assert(left.source0 == right.source0);
        assert(left.source1 == right.source1);
    }

    // Immediate values are data, not kernel identity. Different constants must
    // therefore retain one structural key while preserving their operand data.
    const std::array immediateA = {
        op(XIROpcode::MoveImmediate, 3, 0, 0, 0x1111),
        op(XIROpcode::Add, 8, 3, 4),
        op(XIROpcode::BitXor, 9, 8, 4),
        op(XIROpcode::Add, 10, 9, 3),
    };
    const std::array immediateB = {
        op(XIROpcode::MoveImmediate, 13, 0, 0, 0xdeadbeef),
        op(XIROpcode::Add, 18, 13, 14),
        op(XIROpcode::BitXor, 19, 18, 14),
        op(XIROpcode::Add, 20, 19, 13),
    };
    std::shared_ptr<const XECCompiledProgram> ia;
    std::shared_ptr<const XECCompiledProgram> ib;
    assert(cache.getOrCompile(
        immediateA, ia, hit, diagnostic,
        {.boundaryLiveRegisterMask = uint32_t{1} << 10}));
    assert(cache.getOrCompile(
        immediateB, ib, hit, diagnostic,
        {.boundaryLiveRegisterMask = uint32_t{1} << 20}));
    XECCanonicalKernelPlan ipa;
    XECCanonicalKernelPlan ipb;
    assert(buildXECCanonicalKernelPlan(*ia, ipa, diagnostic));
    assert(buildXECCanonicalKernelPlan(*ib, ipb, diagnostic));
    assert(ipa.regions[0].structuralHash == ipb.regions[0].structuralHash);
    assert(ipa.canonicalOperations[0].immediate !=
           ipb.canonicalOperations[0].immediate);

    return 0;
}
