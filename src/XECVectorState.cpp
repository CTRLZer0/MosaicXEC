/*
 * MosaicXEC — portable persistent two-context vector state
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECVectorState.h>

namespace mosaic::exec {

void packXECVectorState2(const XECMachineState& first,
                         const XECMachineState& second,
                         XECVectorMachineState2& output) noexcept {
    for (uint32_t index = 0; index < 32; ++index) {
        output.registers[index][0] = first.registers[index];
        output.registers[index][1] = second.registers[index];
    }
    output.programCounter[0] = first.programCounter;
    output.programCounter[1] = second.programCounter;
    output.steps[0] = first.steps;
    output.steps[1] = second.steps;
    output.predicate[0] = first.predicate;
    output.predicate[1] = second.predicate;
    output.status[0] = first.status;
    output.status[1] = second.status;
}

void unpackXECVectorState2(const XECVectorMachineState2& source,
                           XECMachineState& first,
                           XECMachineState& second) noexcept {
    for (uint32_t index = 0; index < 32; ++index) {
        first.registers[index] = source.registers[index][0];
        second.registers[index] = source.registers[index][1];
    }
    first.programCounter = source.programCounter[0];
    second.programCounter = source.programCounter[1];
    first.steps = source.steps[0];
    second.steps = source.steps[1];
    first.predicate = source.predicate[0];
    second.predicate = source.predicate[1];
    first.status = source.status[0];
    second.status = source.status[1];
}

}  // namespace mosaic::exec
