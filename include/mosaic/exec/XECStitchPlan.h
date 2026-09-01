/*
 * Mosaic — XEC stitch planning
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <mosaic/exec/XIR.h>
namespace mosaic::exec {
enum class XECStitchPrimitive:uint8_t{Nop=0,MoveImmediate,Move,Add,Subtract,BitAnd,BitOr,BitXor,ShiftLeft,ShiftRight,Load64,Store64,CompareEqual};
enum class XECStitchPlanError:uint8_t{None=0,InvalidXIR,UnsupportedControlFlow,TooLarge};
struct XECStitchStep{XECStitchPrimitive primitive=XECStitchPrimitive::Nop;uint32_t instructionIndex=0;};
struct XECStitchPlan{std::vector<XECStitchStep>steps;uint64_t shapeHash=0;uint64_t contentHash=0;size_t descriptorBytes=0;bool readsMemory=false;bool writesMemory=false;bool writesPredicate=false;[[nodiscard]]bool empty()const noexcept{return steps.empty();}};
struct XECStitchPlanResult{XECStitchPlanError error=XECStitchPlanError::None;XECStitchPlan plan;std::string diagnostic;[[nodiscard]]bool succeeded()const noexcept{return error==XECStitchPlanError::None;}};
[[nodiscard]]std::string_view xecStitchPrimitiveName(XECStitchPrimitive primitive)noexcept;
[[nodiscard]]XECStitchPlanResult buildXECStitchPlan(std::span<const XIRInstruction> program,size_t maximumInstructions=512);
} // namespace mosaic::exec
