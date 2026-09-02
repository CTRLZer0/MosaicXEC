/*
 * MosaicXEC — canonical multi-vector AOT execution
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: executes homogeneous canonical contexts in persistent SoA batches.
 * Adjacent contexts occupy one 128-bit vector; multiple vectors are interleaved
 * instruction-by-instruction to expose independent host ILP. No runtime host
 * code generation or executable-memory transition is used.
 */
#include <mosaic/exec/XECCanonicalAOTExecutor.h>

#include <array>
#include <cstddef>

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define MOSAICXEC_CANONICAL_BATCH_HAS_NEON128 1
#else
#define MOSAICXEC_CANONICAL_BATCH_HAS_NEON128 0
#endif

namespace mosaic::exec {
namespace {

[[nodiscard]] bool batchPlansMatch(const XECCompiledProgram& program,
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

void batchLaneToScalar(const XECVectorBatchState& source,
                       uint32_t lane,
                       XECMachineState& destination) noexcept {
    destination = {};
    for (uint32_t reg = 0; reg < 32; ++reg)
        destination.registers[reg] = source.registers[reg][lane];
    destination.programCounter = source.programCounter[lane];
    destination.steps = source.steps[lane];
    destination.predicate = source.predicate[lane];
    destination.status = source.status[lane];
}

void scalarToBatchLane(const XECMachineState& source,
                       uint32_t lane,
                       XECVectorBatchState& destination) noexcept {
    for (uint32_t reg = 0; reg < 32; ++reg)
        destination.registers[reg][lane] = source.registers[reg];
    destination.programCounter[lane] = source.programCounter;
    destination.steps[lane] = source.steps;
    destination.predicate[lane] = source.predicate;
    destination.status[lane] = source.status;
}

#if MOSAICXEC_CANONICAL_BATCH_HAS_NEON128
template <size_t VectorCount>
inline void recurrence8VectorStep(
    std::array<uint64x2_t, VectorCount>& s0,
    std::array<uint64x2_t, VectorCount>& s1,
    std::array<uint64x2_t, VectorCount>& sum,
    std::array<uint64x2_t, VectorCount>& temp,
    const uint64x2_t shiftMask) noexcept {
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        sum[vector] = vaddq_u64(s0[vector], s1[vector]);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        temp[vector] = veorq_u64(sum[vector], s1[vector]);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector) {
        const uint64x2_t shift = vandq_u64(s1[vector], shiftMask);
        temp[vector] = vshlq_u64(temp[vector], vreinterpretq_s64_u64(shift));
    }
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        temp[vector] = vorrq_u64(temp[vector], sum[vector]);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        temp[vector] = vsubq_u64(temp[vector], s1[vector]);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        temp[vector] = vandq_u64(temp[vector], s0[vector]);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        s0[vector] = vaddq_u64(temp[vector], sum[vector]);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        s1[vector] = veorq_u64(s1[vector], s0[vector]);
}

template <size_t VectorCount>
inline void executeRecurrence8Batch(
    std::array<uint64x2_t, VectorCount>& s0,
    std::array<uint64x2_t, VectorCount>& s1,
    uint32_t repetitions) noexcept {
    static_assert(VectorCount >= 1 && VectorCount <= kXECVectorBatchMaxVectors64x2);
    const uint64x2_t shiftMask = vdupq_n_u64(63U);
    std::array<uint64x2_t, VectorCount> sum{};
    std::array<uint64x2_t, VectorCount> temp{};

    // Recurrence iterations are dependent, but four-way static unrolling removes
    // most loop-control instructions while preserving the inter-vector ILP that
    // hides operation latency. The bounded AOT kernel remains ordinary host code.
    uint32_t iteration = 0;
    for (; repetitions - iteration >= 4U; iteration += 4U) {
        recurrence8VectorStep(s0, s1, sum, temp, shiftMask);
        recurrence8VectorStep(s0, s1, sum, temp, shiftMask);
        recurrence8VectorStep(s0, s1, sum, temp, shiftMask);
        recurrence8VectorStep(s0, s1, sum, temp, shiftMask);
    }
    for (; iteration < repetitions; ++iteration)
        recurrence8VectorStep(s0, s1, sum, temp, shiftMask);
}

template <size_t VectorCount, size_t ScalarCount>
inline void recurrence8HybridStep(
    std::array<uint64x2_t, VectorCount>& vectorS0,
    std::array<uint64x2_t, VectorCount>& vectorS1,
    std::array<uint64x2_t, VectorCount>& vectorSum,
    std::array<uint64x2_t, VectorCount>& vectorTemp,
    std::array<uint64_t, ScalarCount>& scalarS0,
    std::array<uint64_t, ScalarCount>& scalarS1,
    std::array<uint64_t, ScalarCount>& scalarSum,
    std::array<uint64_t, ScalarCount>& scalarTemp,
    const uint64x2_t shiftMask) noexcept {
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        vectorSum[vector] = vaddq_u64(vectorS0[vector], vectorS1[vector]);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t lane = 0; lane < ScalarCount; ++lane)
        scalarSum[lane] = scalarS0[lane] + scalarS1[lane];

#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        vectorTemp[vector] = veorq_u64(vectorSum[vector], vectorS1[vector]);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t lane = 0; lane < ScalarCount; ++lane)
        scalarTemp[lane] = scalarSum[lane] ^ scalarS1[lane];

#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector) {
        const uint64x2_t shift = vandq_u64(vectorS1[vector], shiftMask);
        vectorTemp[vector] = vshlq_u64(
            vectorTemp[vector], vreinterpretq_s64_u64(shift));
    }
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t lane = 0; lane < ScalarCount; ++lane)
        scalarTemp[lane] <<= (scalarS1[lane] & 63U);

#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        vectorTemp[vector] = vorrq_u64(vectorTemp[vector], vectorSum[vector]);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t lane = 0; lane < ScalarCount; ++lane)
        scalarTemp[lane] |= scalarSum[lane];

#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        vectorTemp[vector] = vsubq_u64(vectorTemp[vector], vectorS1[vector]);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t lane = 0; lane < ScalarCount; ++lane)
        scalarTemp[lane] -= scalarS1[lane];

#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        vectorTemp[vector] = vandq_u64(vectorTemp[vector], vectorS0[vector]);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t lane = 0; lane < ScalarCount; ++lane)
        scalarTemp[lane] &= scalarS0[lane];

#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        vectorS0[vector] = vaddq_u64(vectorTemp[vector], vectorSum[vector]);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t lane = 0; lane < ScalarCount; ++lane)
        scalarS0[lane] = scalarTemp[lane] + scalarSum[lane];

#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector)
        vectorS1[vector] = veorq_u64(vectorS1[vector], vectorS0[vector]);
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t lane = 0; lane < ScalarCount; ++lane)
        scalarS1[lane] ^= scalarS0[lane];
}

template <size_t VectorCount, size_t ScalarCount>
inline void executeRecurrence8Hybrid(
    std::array<uint64x2_t, VectorCount>& vectorS0,
    std::array<uint64x2_t, VectorCount>& vectorS1,
    std::array<uint64_t, ScalarCount>& scalarS0,
    std::array<uint64_t, ScalarCount>& scalarS1,
    uint32_t repetitions) noexcept {
    const uint64x2_t shiftMask = vdupq_n_u64(63U);
    std::array<uint64x2_t, VectorCount> vectorSum{};
    std::array<uint64x2_t, VectorCount> vectorTemp{};
    std::array<uint64_t, ScalarCount> scalarSum{};
    std::array<uint64_t, ScalarCount> scalarTemp{};

    uint32_t iteration = 0;
    for (; repetitions - iteration >= 4U; iteration += 4U) {
        recurrence8HybridStep(
            vectorS0, vectorS1, vectorSum, vectorTemp,
            scalarS0, scalarS1, scalarSum, scalarTemp, shiftMask);
        recurrence8HybridStep(
            vectorS0, vectorS1, vectorSum, vectorTemp,
            scalarS0, scalarS1, scalarSum, scalarTemp, shiftMask);
        recurrence8HybridStep(
            vectorS0, vectorS1, vectorSum, vectorTemp,
            scalarS0, scalarS1, scalarSum, scalarTemp, shiftMask);
        recurrence8HybridStep(
            vectorS0, vectorS1, vectorSum, vectorTemp,
            scalarS0, scalarS1, scalarSum, scalarTemp, shiftMask);
    }
    for (; iteration < repetitions; ++iteration) {
        recurrence8HybridStep(
            vectorS0, vectorS1, vectorSum, vectorTemp,
            scalarS0, scalarS1, scalarSum, scalarTemp, shiftMask);
    }
}

template <size_t LaneCount>
inline void finalizeBatchRegion(const XECCompiledRegion& region,
                                XECVectorBatchState& state) noexcept {
    const uint64_t nextPC = static_cast<uint64_t>(region.startPC) +
        region.instructionCount;
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t lane = 0; lane < LaneCount; ++lane) {
        state.programCounter[lane] = nextPC;
        state.steps[lane] += region.instructionCount;
    }
}

template <size_t VectorCount>
void executeBatchRegion(const XECCanonicalKernelRegion& canonicalRegion,
                        const XECCanonicalAOTRegion& planned,
                        const XECCompiledRegion& region,
                        XECVectorBatchState& state) noexcept {
    const uint8_t r0 = canonicalRegion.slotToRegister[0];
    const uint8_t r1 = canonicalRegion.slotToRegister[1];
    std::array<uint64x2_t, VectorCount> s0{};
    std::array<uint64x2_t, VectorCount> s1{};

#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector) {
        const size_t lane = vector * 2U;
        s0[vector] = vld1q_u64(&state.registers[r0][lane]);
        s1[vector] = vld1q_u64(&state.registers[r1][lane]);
    }

    executeRecurrence8Batch(s0, s1, planned.repetitionCount);

#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector) {
        const size_t lane = vector * 2U;
        vst1q_u64(&state.registers[r0][lane], s0[vector]);
        vst1q_u64(&state.registers[r1][lane], s1[vector]);
    }

    finalizeBatchRegion<VectorCount * 2U>(region, state);
}

template <size_t VectorCount, size_t ScalarCount>
void executeHybridBatchRegion(const XECCanonicalKernelRegion& canonicalRegion,
                              const XECCanonicalAOTRegion& planned,
                              const XECCompiledRegion& region,
                              XECVectorBatchState& state) noexcept {
    static_assert(VectorCount * 2U + ScalarCount == kXECVectorBatchMaxContexts);
    const uint8_t r0 = canonicalRegion.slotToRegister[0];
    const uint8_t r1 = canonicalRegion.slotToRegister[1];
    std::array<uint64x2_t, VectorCount> vectorS0{};
    std::array<uint64x2_t, VectorCount> vectorS1{};
    std::array<uint64_t, ScalarCount> scalarS0{};
    std::array<uint64_t, ScalarCount> scalarS1{};

#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector) {
        const size_t lane = vector * 2U;
        vectorS0[vector] = vld1q_u64(&state.registers[r0][lane]);
        vectorS1[vector] = vld1q_u64(&state.registers[r1][lane]);
    }

    constexpr size_t scalarBase = VectorCount * 2U;
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t lane = 0; lane < ScalarCount; ++lane) {
        scalarS0[lane] = state.registers[r0][scalarBase + lane];
        scalarS1[lane] = state.registers[r1][scalarBase + lane];
    }

    executeRecurrence8Hybrid(
        vectorS0, vectorS1, scalarS0, scalarS1, planned.repetitionCount);

#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t vector = 0; vector < VectorCount; ++vector) {
        const size_t lane = vector * 2U;
        vst1q_u64(&state.registers[r0][lane], vectorS0[vector]);
        vst1q_u64(&state.registers[r1][lane], vectorS1[vector]);
    }
#if defined(__clang__)
#pragma clang loop unroll(full)
#endif
    for (size_t lane = 0; lane < ScalarCount; ++lane) {
        state.registers[r0][scalarBase + lane] = scalarS0[lane];
        state.registers[r1][scalarBase + lane] = scalarS1[lane];
    }

    finalizeBatchRegion<kXECVectorBatchMaxContexts>(region, state);
}

[[nodiscard]] bool executeBatchRegionForWidth(
    uint32_t vectorCount,
    const XECCanonicalKernelRegion& canonicalRegion,
    const XECCanonicalAOTRegion& planned,
    const XECCompiledRegion& region,
    XECVectorBatchState& state) noexcept {
    switch (vectorCount) {
        case 1: executeBatchRegion<1>(canonicalRegion, planned, region, state); return true;
        case 2: executeBatchRegion<2>(canonicalRegion, planned, region, state); return true;
        case 3: executeBatchRegion<3>(canonicalRegion, planned, region, state); return true;
        case 4: executeBatchRegion<4>(canonicalRegion, planned, region, state); return true;
        default: return false;
    }
}

[[nodiscard]] bool executeBatchRegionForTopology(
    uint32_t vectorCount,
    XECCanonicalAOTX8Mode x8Mode,
    const XECCanonicalKernelRegion& canonicalRegion,
    const XECCanonicalAOTRegion& planned,
    const XECCompiledRegion& region,
    XECVectorBatchState& state) noexcept {
    if (vectorCount != 4U || x8Mode == XECCanonicalAOTX8Mode::Vector4)
        return executeBatchRegionForWidth(
            vectorCount, canonicalRegion, planned, region, state);

    switch (x8Mode) {
        case XECCanonicalAOTX8Mode::HybridVector3Scalar2:
            executeHybridBatchRegion<3, 2>(canonicalRegion, planned, region, state);
            return true;
        case XECCanonicalAOTX8Mode::HybridVector2Scalar4:
            executeHybridBatchRegion<2, 4>(canonicalRegion, planned, region, state);
            return true;
        case XECCanonicalAOTX8Mode::Vector4:
            return executeBatchRegionForWidth(
                vectorCount, canonicalRegion, planned, region, state);
    }
    return false;
}
#endif

}  // namespace

bool buildXECCanonicalAOTBatchPath(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& plan,
    uint64_t startPC,
    uint64_t instructionBudget,
    XECCanonicalAOTBatchPath& output,
    std::string& diagnostic) {
    output = {};
    diagnostic.clear();
    if (!batchPlansMatch(program, canonical, plan) || program.empty() ||
        program.regionByPC.size() != program.instructions.size() || instructionBudget == 0) {
        diagnostic = "prepared canonical batch path requires matching non-empty plans";
        return false;
    }

    uint64_t consumed = 0;
    uint64_t pc = startPC;
    try {
        while (consumed < instructionBudget) {
            if (pc >= program.instructions.size()) {
                diagnostic = "prepared canonical batch path leaves the compiled program";
                return false;
            }
            const uint32_t token = program.regionByPC[static_cast<size_t>(pc)];
            if (token == 0 || token > program.regions.size() ||
                token > canonical.regions.size() || token > plan.regions.size()) {
                diagnostic = "prepared canonical batch path contains an uncovered PC";
                return false;
            }
            const uint32_t regionIndex = token - 1U;
            const auto& region = program.regions[regionIndex];
            const auto& canonicalRegion = canonical.regions[regionIndex];
            const auto& planned = plan.regions[regionIndex];
            if (!canonicalRegion.enabled || !planned.enabled ||
                planned.kind != XECCanonicalAOTKernelKind::Recurrence8 ||
                region.startPC != pc || region.instructionCount == 0 ||
                region.instructionCount > instructionBudget - consumed) {
                diagnostic = "prepared canonical batch path requires exact Recurrence8 region coverage";
                return false;
            }
            output.regionIndices_.push_back(regionIndex);
            consumed += region.instructionCount;
            pc += region.instructionCount;
        }
    } catch (...) {
        output = {};
        diagnostic = "failed to allocate prepared canonical batch path";
        return false;
    }

    if (consumed != instructionBudget || output.regionIndices_.empty()) {
        output = {};
        diagnostic = "prepared canonical batch path did not consume the exact budget";
        return false;
    }

    output.program_ = &program;
    output.canonical_ = &canonical;
    output.plan_ = &plan;
    output.executionPlanIdentity_ = program.executionPlanIdentity;
    output.startPC_ = startPC;
    output.endPC_ = pc;
    output.instructionBudget_ = instructionBudget;
    output.valid_ = true;
    return true;
}

XECCanonicalAOTBatchResult XECCanonicalAOTCPUExecutor::executePackedBatch(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& plan,
    std::span<std::byte> memory,
    XECVectorBatchState& state,
    uint64_t instructionBudget) const {
    XECCanonicalAOTBatchResult result;
    result.contextCount = state.contextCount;
    result.vectorCount = state.validContextCount() ? state.contextCount / 2U : 0U;
    for (auto& status : result.status)
        status = XECStatus::BackendUnavailable;

    const auto scalarFallback = [&](uint64_t budget) {
        const uint32_t count = state.contextCount <= kXECVectorBatchMaxContexts
            ? state.contextCount : 0U;
        for (uint32_t lane = 0; lane < count; ++lane) {
            XECMachineState scalar{};
            batchLaneToScalar(state, lane, scalar);
            const auto scalarResult = execute(
                program, canonical, plan, memory, scalar, budget);
            scalarToBatchLane(scalar, lane, state);
            result.status[lane] = scalarResult.status;
        }
        result.backend = XECVectorBackend::Scalar;
        result.vectorCount = 0;
    };

#if !MOSAICXEC_CANONICAL_BATCH_HAS_NEON128
    scalarFallback(instructionBudget);
    return result;
#else
    if (!batchPlansMatch(program, canonical, plan) || program.empty() ||
        program.regionByPC.size() != program.instructions.size() ||
        !state.validContextCount() || !state.lockstep() ||
        state.status[0] != static_cast<uint32_t>(XECStatus::Running)) {
        scalarFallback(instructionBudget);
        return result;
    }

    uint64_t consumed = 0;
    while (consumed < instructionBudget && state.lockstep() &&
           state.status[0] == static_cast<uint32_t>(XECStatus::Running)) {
        if (state.programCounter[0] >= program.instructions.size())
            break;
        const size_t pc = static_cast<size_t>(state.programCounter[0]);
        const uint32_t token = program.regionByPC[pc];
        if (token == 0 || token > program.regions.size())
            break;
        const uint32_t regionIndex = token - 1U;
        const auto& region = program.regions[regionIndex];
        const auto& canonicalRegion = canonical.regions[regionIndex];
        const auto& planned = plan.regions[regionIndex];
        const uint64_t remaining = instructionBudget - consumed;
        if (!planned.enabled || planned.kind != XECCanonicalAOTKernelKind::Recurrence8 ||
            region.startPC != pc || remaining < region.instructionCount)
            break;

        if (!executeBatchRegionForWidth(
                state.contextCount / 2U, canonicalRegion, planned, region, state)) {
            scalarFallback(remaining);
            return result;
        }
        consumed += region.instructionCount;
        result.kernelCoveredInstructionsPerContext += region.instructionCount;
    }

    if (consumed != instructionBudget) {
        const uint64_t remaining = instructionBudget - consumed;
        const uint32_t savedVectorCount = result.vectorCount;
        for (uint32_t lane = 0; lane < state.contextCount; ++lane) {
            XECMachineState scalar{};
            batchLaneToScalar(state, lane, scalar);
            const auto scalarResult = execute(
                program, canonical, plan, memory, scalar, remaining);
            scalarToBatchLane(scalar, lane, state);
            result.status[lane] = scalarResult.status;
        }
        if (result.kernelCoveredInstructionsPerContext != 0) {
            result.backend = XECVectorBackend::NEON128;
            result.vectorCount = savedVectorCount;
        } else {
            result.backend = XECVectorBackend::Scalar;
            result.vectorCount = 0;
        }
        return result;
    }

    result.backend = XECVectorBackend::NEON128;
    for (uint32_t lane = 0; lane < state.contextCount; ++lane) {
        if (state.status[lane] == static_cast<uint32_t>(XECStatus::Running))
            state.status[lane] = static_cast<uint32_t>(XECStatus::BudgetExhausted);
        result.status[lane] = static_cast<XECStatus>(state.status[lane]);
    }
    return result;
#endif
}

XECCanonicalAOTPreparedBatchResult XECCanonicalAOTCPUExecutor::executePreparedPackedBatch(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& plan,
    const XECCanonicalAOTBatchPath& path,
    XECVectorBatchState& state,
    XECCanonicalAOTX8Mode x8Mode) const noexcept {
    XECCanonicalAOTPreparedBatchResult result;
    result.contextCount = state.contextCount;
    result.vectorCount = state.validContextCount() ? state.contextCount / 2U : 0U;

#if !MOSAICXEC_CANONICAL_BATCH_HAS_NEON128
    (void)program;
    (void)canonical;
    (void)plan;
    (void)path;
    (void)state;
    (void)x8Mode;
    return result;
#else
    if (!path.valid_ || path.program_ != &program || path.canonical_ != &canonical ||
        path.plan_ != &plan ||
        (path.executionPlanIdentity_ != 0 && program.executionPlanIdentity != 0 &&
         path.executionPlanIdentity_ != program.executionPlanIdentity) ||
        !state.validContextCount() || !state.lockstep() ||
        state.status[0] != static_cast<uint32_t>(XECStatus::Running) ||
        state.programCounter[0] != path.startPC_ ||
        (x8Mode != XECCanonicalAOTX8Mode::Vector4 &&
         state.contextCount != kXECVectorBatchMaxContexts))
        return result;

    const uint32_t vectorCount = state.contextCount / 2U;
    uint64_t covered = 0;
    for (const uint32_t regionIndex : path.regionIndices_) {
        const auto& region = program.regions[regionIndex];
        const auto& canonicalRegion = canonical.regions[regionIndex];
        const auto& planned = plan.regions[regionIndex];
        if (!executeBatchRegionForTopology(
                vectorCount, x8Mode, canonicalRegion, planned, region, state))
            return result;
        covered += region.instructionCount;
    }

    if (covered != path.instructionBudget_ || state.programCounter[0] != path.endPC_)
        return result;

    for (uint32_t lane = 0; lane < state.contextCount; ++lane) {
        if (state.status[lane] == static_cast<uint32_t>(XECStatus::Running))
            state.status[lane] = static_cast<uint32_t>(XECStatus::BudgetExhausted);
    }

    result.backend = XECVectorBackend::NEON128;
    result.kernelCoveredInstructionsPerContext = covered;
    result.completed = true;
    return result;
#endif
}

XECCanonicalAOTPreparedStreamResult XECCanonicalAOTCPUExecutor::executePreparedPackedStream(
    const XECCompiledProgram& program,
    const XECCanonicalKernelPlan& canonical,
    const XECCanonicalAOTPlan& plan,
    const XECCanonicalAOTBatchPath& path,
    std::span<XECVectorBatchState> states,
    XECCanonicalAOTX8Mode x8Mode) const noexcept {
    XECCanonicalAOTPreparedStreamResult result;
#if !MOSAICXEC_CANONICAL_BATCH_HAS_NEON128
    (void)program;
    (void)canonical;
    (void)plan;
    (void)path;
    (void)states;
    (void)x8Mode;
    return result;
#else
    if (states.empty() || !path.valid_ || path.program_ != &program ||
        path.canonical_ != &canonical || path.plan_ != &plan ||
        (path.executionPlanIdentity_ != 0 && program.executionPlanIdentity != 0 &&
         path.executionPlanIdentity_ != program.executionPlanIdentity))
        return result;

    const uint32_t contextCount = states.front().contextCount;
    if (contextCount < 2U || contextCount > kXECVectorBatchMaxContexts ||
        (contextCount & 1U) != 0U ||
        (x8Mode != XECCanonicalAOTX8Mode::Vector4 &&
         contextCount != kXECVectorBatchMaxContexts))
        return result;

    // Validate the complete stream before the first architectural write. This
    // gives persistent workers one fail-closed admission point per stream rather
    // than rebuilding a result/path contract for every individual wave.
    for (const auto& state : states) {
        if (!state.validContextCount() || state.contextCount != contextCount ||
            !state.lockstep() ||
            state.status[0] != static_cast<uint32_t>(XECStatus::Running) ||
            state.programCounter[0] != path.startPC_)
            return result;
    }

    const uint32_t vectorCount = contextCount / 2U;
    for (auto& state : states) {
        for (const uint32_t regionIndex : path.regionIndices_) {
            const auto& region = program.regions[regionIndex];
            const auto& canonicalRegion = canonical.regions[regionIndex];
            const auto& planned = plan.regions[regionIndex];
            if (!executeBatchRegionForTopology(
                    vectorCount, x8Mode, canonicalRegion, planned, region, state))
                return result;
        }
        if (state.programCounter[0] != path.endPC_)
            return result;
        for (uint32_t lane = 0; lane < contextCount; ++lane) {
            if (state.status[lane] == static_cast<uint32_t>(XECStatus::Running))
                state.status[lane] = static_cast<uint32_t>(XECStatus::BudgetExhausted);
        }
    }

    result.backend = XECVectorBackend::NEON128;
    result.kernelCoveredInstructionsPerContext = path.instructionBudget_;
    result.completedBatches = states.size();
    result.contextCount = contextCount;
    result.vectorCount = vectorCount;
    result.completed = true;
    return result;
#endif
}

}  // namespace mosaic::exec
