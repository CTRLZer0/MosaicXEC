/*
 * Mosaic — XEC ARM64 execution gateway patching
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once
#include <cstdint>
namespace mosaic::exec {
enum class XECARM64IndirectBranchKind:uint8_t{None=0,Branch,BranchLink};
struct XECARM64IndirectBranch{XECARM64IndirectBranchKind kind=XECARM64IndirectBranchKind::None;uint8_t targetRegister=0;[[nodiscard]]bool supported()const noexcept{return kind!=XECARM64IndirectBranchKind::None;}};
[[nodiscard]]XECARM64IndirectBranch decodeXECARM64IndirectBranch(uint32_t instruction)noexcept;
[[nodiscard]]bool encodeXECARM64GatewayBranch(uint64_t instructionAddress,uint64_t gatewayAddress,bool link,uint32_t& instruction)noexcept;
} // namespace mosaic::exec
