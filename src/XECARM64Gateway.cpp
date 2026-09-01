/*
 * Mosaic — XEC ARM64 execution gateway patching
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECARM64Gateway.h>
#include <cstdint>
#include <limits>
namespace mosaic::exec { namespace {
constexpr uint32_t kMask=0xfffffc1fU,kBR=0xd61f0000U,kBLR=0xd63f0000U,kB=0x14000000U,kBL=0x94000000U;constexpr int64_t kMin=-(int64_t{1}<<27),kMax=(int64_t{1}<<27)-4;}
XECARM64IndirectBranch decodeXECARM64IndirectBranch(uint32_t instruction)noexcept{uint32_t fixed=instruction&kMask;XECARM64IndirectBranch r;if(fixed==kBR)r.kind=XECARM64IndirectBranchKind::Branch;else if(fixed==kBLR)r.kind=XECARM64IndirectBranchKind::BranchLink;else return r;r.targetRegister=static_cast<uint8_t>((instruction>>5U)&0x1fU);return r;}
bool encodeXECARM64GatewayBranch(uint64_t from,uint64_t to,bool link,uint32_t&instruction)noexcept{instruction=0;if((from&3U)||(to&3U))return false;int64_t delta=0;if(to>=from){uint64_t d=to-from;if(d>static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))return false;delta=static_cast<int64_t>(d);}else{uint64_t d=from-to;if(d>static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))return false;delta=-static_cast<int64_t>(d);}if(delta%4||delta<kMin||delta>kMax)return false;uint32_t imm26=static_cast<uint32_t>(delta/4)&0x03ffffffU;instruction=(link?kBL:kB)|imm26;return true;}
} // namespace mosaic::exec
