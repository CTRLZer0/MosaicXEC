/*
 * Mosaic — XEC hot-block admission
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECHotBlockAdmission.h>
#include <algorithm>
#include <limits>
namespace mosaic::exec {
XECHotBlockAdmissionTable::XECHotBlockAdmissionTable(XECHotBlockAdmissionConfig config):config_(config){entries_.reserve(config_.maxEntries);}
bool XECHotBlockAdmissionTable::sameProgram(std::span<const XIRInstruction> lhs,std::span<const XIRInstruction> rhs)noexcept{if(lhs.size()!=rhs.size())return false;for(size_t i=0;i<lhs.size();++i){const auto&a=lhs[i];const auto&b=rhs[i];if(a.opcode!=b.opcode||a.destination!=b.destination||a.source0!=b.source0||a.source1!=b.source1||a.immediate!=b.immediate)return false;}return true;}
bool XECHotBlockAdmissionTable::instructionBudgetAllows(size_t n)const noexcept{return n<=config_.maxResidentInstructions&&residentInstructions_<=config_.maxResidentInstructions-n;}
uint64_t XECHotBlockAdmissionTable::nextUseStamp()noexcept{if(useClock_==std::numeric_limits<uint64_t>::max()){std::vector<Entry*> order;try{order.reserve(entries_.size());for(auto&e:entries_)order.push_back(&e);std::sort(order.begin(),order.end(),[](const Entry*l,const Entry*r){return l->lastUse<r->lastUse;});uint64_t s=0;for(auto*e:order)e->lastUse=++s;useClock_=s;}catch(...){for(auto&e:entries_)e.lastUse=0;useClock_=0;}}return ++useClock_;}
bool XECHotBlockAdmissionTable::containsHandle(std::span<const uint64_t> handles,uint64_t handle)noexcept{return std::find(handles.begin(),handles.end(),handle)!=handles.end();}
XECHotBlockAdmissionResult XECHotBlockAdmissionTable::acquire(uint64_t hash,XECHotBlockModel model,std::span<const XIRInstruction> program){if(program.empty())return{};bool collision=false;for(auto&e:entries_){if(e.contentHash!=hash)continue;if(e.model==model&&sameProgram(e.program,program)){e.lastUse=nextUseStamp();++stats_.reuses;return{.status=XECHotBlockAdmissionStatus::Reused,.handle=e.handle};}collision=true;}if(collision)++stats_.hashCollisions;if(entries_.size()>=config_.maxEntries){++stats_.rejectedByEntryBudget;return{.status=XECHotBlockAdmissionStatus::EntryCapacityExceeded};}if(!instructionBudgetAllows(program.size())){++stats_.rejectedByInstructionBudget;return{.status=XECHotBlockAdmissionStatus::InstructionBudgetExceeded};}if(nextHandle_==0||nextHandle_==std::numeric_limits<uint64_t>::max())return{.status=XECHotBlockAdmissionStatus::HandleSpaceExhausted};Entry e;e.handle=nextHandle_++;e.contentHash=hash;e.lastUse=nextUseStamp();e.model=model;try{e.program.assign(program.begin(),program.end());entries_.push_back(std::move(e));}catch(...){--nextHandle_;return{.status=XECHotBlockAdmissionStatus::InvalidProgram};}residentInstructions_+=program.size();++stats_.inserts;stats_.residentEntries=entries_.size();stats_.residentInstructions=residentInstructions_;return{.status=XECHotBlockAdmissionStatus::Inserted,.handle=entries_.back().handle};}
bool XECHotBlockAdmissionTable::touch(uint64_t handle)noexcept{if(!handle)return false;auto i=std::find_if(entries_.begin(),entries_.end(),[&](const Entry&e){return e.handle==handle;});if(i==entries_.end())return false;i->lastUse=nextUseStamp();if(stats_.touches!=std::numeric_limits<uint64_t>::max())++stats_.touches;return true;}
uint64_t XECHotBlockAdmissionTable::leastRecentlyUsed(std::span<const uint64_t> excluded)const noexcept{const Entry*c=nullptr;for(const auto&e:entries_){if(containsHandle(excluded,e.handle))continue;if(!c||e.lastUse<c->lastUse||(e.lastUse==c->lastUse&&e.handle<c->handle))c=&e;}return c?c->handle:0;}
bool XECHotBlockAdmissionTable::erase(uint64_t handle)noexcept{auto i=std::find_if(entries_.begin(),entries_.end(),[&](const Entry&e){return e.handle==handle;});if(i==entries_.end())return false;residentInstructions_-=i->program.size();entries_.erase(i);stats_.residentEntries=entries_.size();stats_.residentInstructions=residentInstructions_;return true;}
XECHotBlockAdmissionStats XECHotBlockAdmissionTable::stats()const noexcept{auto r=stats_;r.residentEntries=entries_.size();r.residentInstructions=residentInstructions_;return r;}
void XECHotBlockAdmissionTable::clear()noexcept{entries_.clear();residentInstructions_=0;useClock_=0;stats_.residentEntries=0;stats_.residentInstructions=0;}
} // namespace mosaic::exec
