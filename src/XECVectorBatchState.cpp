/*
 * MosaicXEC — portable persistent multi-context vector state
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECVectorBatchState.h>

namespace mosaic::exec {

bool packXECVectorBatchState(std::span<const XECMachineState> source,
                             XECVectorBatchState& output) noexcept {
    output = {};
    if (source.size() < 2 || source.size() > kXECVectorBatchMaxContexts ||
        (source.size() & 1U) != 0)
        return false;

    output.contextCount = static_cast<uint32_t>(source.size());
    for (uint32_t lane = 0; lane < output.contextCount; ++lane) {
        for (uint32_t reg = 0; reg < 32; ++reg)
            output.registers[reg][lane] = source[lane].registers[reg];
        output.programCounter[lane] = source[lane].programCounter;
        output.steps[lane] = source[lane].steps;
        output.predicate[lane] = source[lane].predicate;
        output.status[lane] = source[lane].status;
    }
    return true;
}

bool unpackXECVectorBatchState(const XECVectorBatchState& source,
                               std::span<XECMachineState> output) noexcept {
    if (!source.validContextCount() || output.size() < source.contextCount)
        return false;

    for (uint32_t lane = 0; lane < source.contextCount; ++lane) {
        for (uint32_t reg = 0; reg < 32; ++reg)
            output[lane].registers[reg] = source.registers[reg][lane];
        output[lane].programCounter = source.programCounter[lane];
        output[lane].steps = source.steps[lane];
        output[lane].predicate = source.predicate[lane];
        output[lane].status = source.status[lane];
    }
    return true;
}

}  // namespace mosaic::exec
