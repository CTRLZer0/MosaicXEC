/*
 * Mosaic — XEC in-flight ownership
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECInFlightOwnership.h>
#include <algorithm>
namespace mosaic::exec {
XECInFlightOwnership::XECInFlightOwnership(size_t n):owners_(n,0),validationStamps_(n,0){}
void XECInFlightOwnership::advanceValidationEpoch()noexcept{++validationEpoch_;if(validationEpoch_)return;std::fill(validationStamps_.begin(),validationStamps_.end(),0);validationEpoch_=1;}
bool XECInFlightOwnership::reserve(uint64_t ticket,std::span<const uint32_t> contexts,XECInFlightAccess access,std::string& diagnostic){diagnostic.clear();if(!ticket){diagnostic="XEC in-flight ticket zero is reserved";return false;}if(contexts.empty()){diagnostic="XEC in-flight reservation requires at least one context";return false;}if(access.writesMemory)access.readsMemory=true;if(access.writesMemory){if(memoryWriterTicket_||memoryReaderCount_){diagnostic="XEC guest-memory writer conflicts with in-flight memory access";return false;}}else if(access.readsMemory&&memoryWriterTicket_){diagnostic="XEC guest-memory reader conflicts with in-flight writer";return false;}advanceValidationEpoch();for(uint32_t c:contexts){if(c>=owners_.size()){diagnostic="XEC in-flight context index is out of range";return false;}if(validationStamps_[c]==validationEpoch_){diagnostic="XEC in-flight reservation contains duplicate context";return false;}validationStamps_[c]=validationEpoch_;if(owners_[c]){diagnostic="XEC context is already owned by in-flight work";return false;}}for(uint32_t c:contexts)owners_[c]=ticket;ownedContextCount_+=contexts.size();if(access.writesMemory)memoryWriterTicket_=ticket;else if(access.readsMemory)++memoryReaderCount_;return true;}
void XECInFlightOwnership::release(uint64_t ticket,std::span<const uint32_t> contexts,XECInFlightAccess access)noexcept{if(!ticket)return;if(access.writesMemory)access.readsMemory=true;size_t released=0;for(uint32_t c:contexts)if(c<owners_.size()&&owners_[c]==ticket){owners_[c]=0;++released;}ownedContextCount_-=std::min(ownedContextCount_,released);if(!released)return;if(access.writesMemory){if(memoryWriterTicket_==ticket)memoryWriterTicket_=0;}else if(access.readsMemory&&memoryReaderCount_)--memoryReaderCount_;}
void XECInFlightOwnership::reset()noexcept{std::fill(owners_.begin(),owners_.end(),0);std::fill(validationStamps_.begin(),validationStamps_.end(),0);ownedContextCount_=0;memoryReaderCount_=0;memoryWriterTicket_=0;validationEpoch_=0;}
uint64_t XECInFlightOwnership::owner(size_t i)const noexcept{return i<owners_.size()?owners_[i]:0;}
} // namespace mosaic::exec
