/* MosaicXEC optimized plan/result cache contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include <mosaic/exec/XECExecutionPlanCache.h>
#include <mosaic/exec/XECRegionResultCache.h>

using namespace mosaic::exec;

namespace {
XIRInstruction op(XIROpcode code, uint32_t dst = 0, uint32_t s0 = 0,
                  uint32_t s1 = 0, uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), dst, s0, s1, imm};
}
}

int main() {
    const std::array program = {
        op(XIROpcode::Move, 1, 0),
        op(XIROpcode::Add, 2, 1, 0),
        op(XIROpcode::BitXor, 3, 2, 0),
        op(XIROpcode::ShiftRight, 4, 3, 0),
        op(XIROpcode::BitOr, 5, 4, 2),
        op(XIROpcode::Subtract, 6, 5, 0),
        op(XIROpcode::BitAnd, 7, 6, 3),
        op(XIROpcode::Add, 8, 7, 1),
    };

    constexpr uint32_t kArchitecturalLiveOut = uint32_t{1} << 8;
    XECExecutionPlanCache plans;
    std::shared_ptr<const XECCompiledProgram> first;
    std::string diagnostic;
    bool hit = true;
    assert(plans.getOrCompile(
        program, first, hit, diagnostic,
        {.boundaryLiveRegisterMask = kArchitecturalLiveOut}));
    assert(!hit);
    assert(first);
    assert(first->executionPlanIdentity != 0);
    assert(first->regions.size() == 1);
    assert(first->regions[0].resultCacheEligible);
    assert(first->regions[0].liveInRegisterMask == (uint32_t{1} << 0));
    assert(first->regions[0].liveOutRegisterMask == kArchitecturalLiveOut);

    std::shared_ptr<const XECCompiledProgram> second;
    assert(plans.getOrCompile(
        program, second, hit, diagnostic,
        {.boundaryLiveRegisterMask = kArchitecturalLiveOut}));
    assert(hit);
    assert(second == first);
    const auto planSnapshot = plans.snapshot();
    assert(planSnapshot.planCount == 1);
    assert(planSnapshot.hits == 1);
    assert(planSnapshot.misses == 1);
    assert(planSnapshot.bypasses == 0);

    // The live-out contract is part of plan identity. A conservative all-register
    // plan must not alias the emulator-style temporary-eliding plan above.
    std::shared_ptr<const XECCompiledProgram> conservative;
    assert(plans.getOrCompile(program, conservative, hit, diagnostic));
    assert(!hit);
    assert(conservative != first);
    assert(conservative->executionPlanIdentity != first->executionPlanIdentity);

    // Result-cache dependencies are derived from the *optimized* operation
    // stream. Canonical XIR says r5 is read by r3 = r5 ^ r5, but quickening
    // proves r3=0 and r4=0|r0, so the cached result really depends only on r0.
    const std::array severedDependency = {
        op(XIROpcode::MoveImmediate, 9, 0, 0, 0),
        op(XIROpcode::BitXor, 3, 5, 5),
        op(XIROpcode::BitOr, 4, 3, 0),
        op(XIROpcode::Add, 6, 4, 9),
    };
    std::shared_ptr<const XECCompiledProgram> severedPlan;
    assert(plans.getOrCompile(
        severedDependency, severedPlan, hit, diagnostic,
        {.boundaryLiveRegisterMask = uint32_t{1} << 6}));
    assert(!hit);
    assert(severedPlan->fastOperations.size() == 1);
    assert(severedPlan->fastOperations[0].opcode == static_cast<uint8_t>(XIROpcode::Move));
    assert(severedPlan->fastOperations[0].destination == 6);
    assert(severedPlan->fastOperations[0].source0 == 0);
    assert(severedPlan->regions[0].liveInRegisterMask == (uint32_t{1} << 0));
    assert((severedPlan->regions[0].liveInRegisterMask & (uint32_t{1} << 5)) == 0);

    XECCPUExecutor executor;
    XECRegionResultCache results({
        .capacity = 16,
        .minimumRegionInstructions = 8,
        .maximumLiveInRegisters = 1,
        .maximumLiveOutRegisters = 1,
    });
    std::array<std::byte, 1> memory{};

    // First input is a miss and executes the optimized region normally.
    XECMachineState cold{};
    cold.registers[0] = 3;
    const auto coldResult = executor.executeWithResultCache(
        *first, memory, cold, program.size(), results);
    assert(coldResult.status == XECStatus::BudgetExhausted);
    assert(cold.steps == program.size());
    assert(cold.programCounter == program.size());
    assert(cold.registers[8] == 4);
    auto resultSnapshot = results.snapshot();
    assert(resultSnapshot.hits == 0);
    assert(resultSnapshot.misses == 1);
    assert(resultSnapshot.inserts == 1);

    // Identical architectural live-in state can now skip the whole dynamic
    // region and apply only the cached live-out register value.
    XECMachineState warm{};
    warm.registers[0] = 3;
    const auto warmResult = executor.executeWithResultCache(
        *first, memory, warm, program.size(), results);
    assert(warmResult.status == XECStatus::BudgetExhausted);
    assert(warm.steps == program.size());
    assert(warm.programCounter == program.size());
    assert(warm.registers[8] == 4);
    resultSnapshot = results.snapshot();
    assert(resultSnapshot.hits == 1);
    assert(resultSnapshot.misses == 1);

    // A different exact live-in value cannot alias the cached result even if it
    // maps to the same direct-mapped slot after hashing.
    XECMachineState changed{};
    changed.registers[0] = 4;
    const auto changedResult = executor.executeWithResultCache(
        *first, memory, changed, program.size(), results);
    assert(changedResult.status == XECStatus::BudgetExhausted);
    assert(changed.registers[8] != 4 || changed.registers[0] != 3);
    resultSnapshot = results.snapshot();
    assert(resultSnapshot.misses == 2);

    // Conservative plans remain ineligible under a deliberately small result
    // cache live-set budget and therefore take the ordinary optimized path.
    XECMachineState conservativeState{};
    conservativeState.registers[0] = 3;
    const auto before = results.snapshot();
    const auto conservativeResult = executor.executeWithResultCache(
        *conservative, memory, conservativeState, program.size(), results);
    assert(conservativeResult.status == XECStatus::BudgetExhausted);
    const auto after = results.snapshot();
    assert(after.hits == before.hits && after.misses == before.misses);

    // Cache limits must never become execution limits. Once the single retained
    // slot is occupied, a second distinct XIR program is still fully compiled and
    // returned; it simply bypasses retention and therefore misses again later.
    XECExecutionPlanCache bounded({
        .maxPlans = 1,
        .maxInstructions = program.size(),
        .maxFastOperations = program.size(),
    });
    std::shared_ptr<const XECCompiledProgram> boundedPlan;
    assert(bounded.getOrCompile(
        program, boundedPlan, hit, diagnostic,
        {.boundaryLiveRegisterMask = kArchitecturalLiveOut}));
    assert(!hit && diagnostic.empty());
    const auto retainedPlan = boundedPlan;

    auto changedProgram = program;
    changedProgram[0].source0 = 9;
    assert(bounded.getOrCompile(
        changedProgram, boundedPlan, hit, diagnostic,
        {.boundaryLiveRegisterMask = kArchitecturalLiveOut}));
    assert(!hit && diagnostic.empty());
    assert(boundedPlan && boundedPlan != retainedPlan);
    auto boundedSnapshot = bounded.snapshot();
    assert(boundedSnapshot.planCount == 1);
    assert(boundedSnapshot.bypasses == 1);

    std::shared_ptr<const XECCompiledProgram> changedAgain;
    assert(bounded.getOrCompile(
        changedProgram, changedAgain, hit, diagnostic,
        {.boundaryLiveRegisterMask = kArchitecturalLiveOut}));
    assert(!hit);
    boundedSnapshot = bounded.snapshot();
    assert(boundedSnapshot.planCount == 1);
    assert(boundedSnapshot.bypasses == 2);

    return 0;
}
