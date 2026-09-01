/*
 * Mosaic — XEC trace planning
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>
#include <mosaic/exec/XECBlock.h>
#include <mosaic/exec/XIR.h>
namespace mosaic::exec {
struct XECTraceSourceBlock{XECBlockKey key{};std::span<const XIRInstruction> program;uint64_t fallthroughGuestAddress=0;};
struct XECTraceBoundary{XECBlockKey key{};size_t instructionOffset=0;size_t instructionCount=0;};
struct XECTracePlan{std::vector<XIRInstruction> program;std::vector<XECTraceBoundary> boundaries;uint64_t fingerprint=0;bool readsMemory=false;bool writesMemory=false;[[nodiscard]]bool empty()const noexcept{return program.empty();}};
enum class XECTracePlanError:uint8_t{None=0,EmptyInput,TooManyBlocks,TooManyInstructions,InvalidBlock,UnsupportedControlFlow,UnprovenFallthrough,Cycle,AllocationFailure};
struct XECTracePlanResult{XECTracePlanError error=XECTracePlanError::None;XECTracePlan plan;std::string diagnostic;[[nodiscard]]bool succeeded()const noexcept{return error==XECTracePlanError::None;}};
struct XECTracePlanLimits{size_t maxBlocks=16;size_t maxInstructions=2048;};
[[nodiscard]]XECTracePlanResult buildXECTracePlan(std::span<const XECTraceSourceBlock> blocks,XECTracePlanLimits limits={});
} // namespace mosaic::exec
