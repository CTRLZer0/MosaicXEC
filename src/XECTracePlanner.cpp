/*
 * MosaicXEC — XEC trace planning
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECTracePlanner.h>

#include <exception>
#include <unordered_set>

#include <mosaic/exec/XECCheckedArithmetic.h>
#include <mosaic/exec/XIRAnalysis.h>

namespace mosaic::exec { namespace {
constexpr uint64_t kOffset=1469598103934665603ULL,kPrime=1099511628211ULL;
void hashWord(uint64_t&h,uint64_t v)noexcept{for(unsigned s=0;s<64;s+=8){h^=static_cast<uint8_t>((v>>s)&0xffU);h*=kPrime;}}
bool unsupported(std::span<const XIRInstruction>p)noexcept{for(const auto&i:p)if(hasEffect(effectsForInstruction(i),XIREffect::ControlFlow))return true;return false;}
void effects(XECTracePlan&p,std::span<const XIRInstruction>x)noexcept{for(const auto&i:x){auto e=effectsForInstruction(i);if(hasEffect(e,XIREffect::ReadsMemory))p.readsMemory=true;if(hasEffect(e,XIREffect::WritesMemory))p.writesMemory=true;}}
void hashBlock(uint64_t&h,const XECTraceSourceBlock&b)noexcept{hashWord(h,b.key.guestAddress);hashWord(h,b.key.generation);hashWord(h,b.program.size());for(const auto&i:b.program){hashWord(h,i.opcode);hashWord(h,i.destination);hashWord(h,i.source0);hashWord(h,i.source1);hashWord(h,i.immediate);}}
}
XECTracePlanResult buildXECTracePlan(std::span<const XECTraceSourceBlock> blocks,XECTracePlanLimits limits){XECTracePlanResult r;if(blocks.empty()){r.error=XECTracePlanError::EmptyInput;r.diagnostic="XEC trace planner requires at least one source block";return r;}if(!limits.maxBlocks||blocks.size()>limits.maxBlocks){r.error=XECTracePlanError::TooManyBlocks;r.diagnostic="XEC trace exceeds the configured block limit";return r;}if(!limits.maxInstructions){r.error=XECTracePlanError::TooManyInstructions;r.diagnostic="XEC trace instruction limit is zero";return r;}size_t total=0;for(const auto&b:blocks){size_t next=0;if(!xecCheckedAdd(total,b.program.size(),next)||next>limits.maxInstructions){r.error=XECTracePlanError::TooManyInstructions;r.diagnostic="XEC trace exceeds the configured instruction limit";return r;}total=next;}try{r.plan.program.reserve(total);r.plan.boundaries.reserve(blocks.size());std::unordered_set<uint64_t>visited;visited.reserve(blocks.size());uint64_t fingerprint=kOffset;hashWord(fingerprint,blocks.size());for(size_t n=0;n<blocks.size();++n){const auto&b=blocks[n];if(b.program.empty()||!validateXIR(b.program).valid()){r.plan={};r.error=XECTracePlanError::InvalidBlock;r.diagnostic="XEC trace contains an empty or structurally invalid XIR block";return r;}if(unsupported(b.program)){r.plan={};r.error=XECTracePlanError::UnsupportedControlFlow;r.diagnostic="XEC trace tier currently accepts straight-line nonterminal blocks only";return r;}if(!visited.insert(b.key.guestAddress).second){r.plan={};r.error=XECTracePlanError::Cycle;r.diagnostic="XEC trace contains a repeated guest address";return r;}if(n+1<blocks.size()&&(!b.fallthroughGuestAddress||b.fallthroughGuestAddress!=blocks[n+1].key.guestAddress)){r.plan={};r.error=XECTracePlanError::UnprovenFallthrough;r.diagnostic="XEC trace frontend did not prove the next guest fallthrough edge";return r;}size_t offset=r.plan.program.size();r.plan.boundaries.push_back({.key=b.key,.instructionOffset=offset,.instructionCount=b.program.size()});r.plan.program.insert(r.plan.program.end(),b.program.begin(),b.program.end());effects(r.plan,b.program);hashBlock(fingerprint,b);}r.plan.fingerprint=fingerprint?fingerprint:1;return r;}catch(const std::exception&){r.plan={};r.error=XECTracePlanError::AllocationFailure;r.diagnostic="XEC trace planner could not allocate bounded trace metadata";return r;}}
} // namespace mosaic::exec
