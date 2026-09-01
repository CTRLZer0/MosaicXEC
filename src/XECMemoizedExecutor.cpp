/*
 * MosaicXEC — guarded memoized CPU executor
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: optional wrapper around the baseline CPU executor that can replace a
 * completed pure region with an exact live-in -> live-out cache hit.
 */
#include <mosaic/exec/XECExecutor.h>

#include <mosaic/exec/XECRegionResultCache.h>

namespace mosaic::exec {

XECExecutionResult XECCPUExecutor::executeWithResultCache(
    const XECCompiledProgram& program,
    std::span<std::byte> memory,
    XECMachineState& state,
    uint64_t instructionBudget,
    XECRegionResultCache& resultCache) const {
    if (program.executionPlanIdentity == 0 || program.empty() ||
        program.regionByPC.size() != program.instructions.size())
        return execute(program, memory, state, instructionBudget);

    if (state.status != static_cast<uint32_t>(XECStatus::Running))
        return execute(program, memory, state, instructionBudget);

    uint64_t consumed = 0;
    while (consumed < instructionBudget &&
           state.status == static_cast<uint32_t>(XECStatus::Running)) {
        if (state.programCounter >= program.instructions.size())
            return execute(program, memory, state, instructionBudget - consumed);

        const size_t pc = static_cast<size_t>(state.programCounter);
        const uint32_t token = program.regionByPC[pc];
        const uint64_t remaining = instructionBudget - consumed;

        if (token != 0 && token <= program.regions.size()) {
            const auto& region = program.regions[token - 1];
            if (region.startPC == pc && region.instructionCount != 0 &&
                remaining >= region.instructionCount && resultCache.eligible(region)) {
                if (resultCache.tryApply(
                        program.executionPlanIdentity, token, region, state)) {
                    state.programCounter = static_cast<uint64_t>(region.startPC) +
                                           region.instructionCount;
                    state.steps += region.instructionCount;
                    consumed += region.instructionCount;
                    continue;
                }

                // Misses execute through the already optimized baseline region.
                // Snapshotting the 280-byte machine state happens only on a
                // cache-eligible miss, never on a hit or ordinary execution.
                const XECMachineState before = state;
                const auto result = execute(
                    program, memory, state, region.instructionCount);
                const uint64_t delta = state.steps - before.steps;
                consumed += delta;

                if (delta == region.instructionCount &&
                    result.status == XECStatus::BudgetExhausted) {
                    resultCache.record(
                        program.executionPlanIdentity, token, region, before, state);
                    state.status = static_cast<uint32_t>(XECStatus::Running);
                    continue;
                }
                return result;
            }
        }

        // Once execution leaves a memoizable full-region boundary, the stable
        // baseline consumes the remaining budget. This keeps branches, partial
        // budgets, memory operations and exceptional paths identical.
        return execute(program, memory, state, remaining);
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
