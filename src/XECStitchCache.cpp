/*
 * Mosaic — XEC stitch-shape cache
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECStitchCache.h>
#include <algorithm>
#include <limits>
namespace mosaic::exec { namespace {
bool cacheable(const XECStitchPlan&p)noexcept{if(!p.shapeHash||p.steps.empty()||!p.descriptorBytes||p.descriptorBytes%sizeof(XIRInstruction))return false;size_t count=p.descriptorBytes/sizeof(XIRInstruction);if(!count)return false;for(const auto&s:p.steps)if(s.instructionIndex>=count||xecStitchPrimitiveName(s.primitive).empty())return false;return true;}
std::shared_ptr<const XECStitchShape>makeShape(const XECStitchPlan&p){auto s=std::make_shared<XECStitchShape>();s->shapeHash=p.shapeHash;s->descriptorBytes=p.descriptorBytes;s->steps=p.steps;s->readsMemory=p.readsMemory;s->writesMemory=p.writesMemory;s->writesPredicate=p.writesPredicate;return s;}}
bool xecStitchShapeEquivalent(const XECStitchShape&s,const XECStitchPlan&p)noexcept{if(s.shapeHash!=p.shapeHash||s.descriptorBytes!=p.descriptorBytes||s.readsMemory!=p.readsMemory||s.writesMemory!=p.writesMemory||s.writesPredicate!=p.writesPredicate||s.steps.size()!=p.steps.size())return false;for(size_t n=0;n<s.steps.size();++n)if(s.steps[n].primitive!=p.steps[n].primitive||s.steps[n].instructionIndex!=p.steps[n].instructionIndex)return false;return true;}
XECStitchShapeCache::XECStitchShapeCache(size_t c):capacity_(c){entries_.reserve(capacity_);}
uint64_t XECStitchShapeCache::nextUseStampLocked()noexcept{if(useClock_==std::numeric_limits<uint64_t>::max()){for(auto&e:entries_)e.lastUse=0;useClock_=0;}return++useClock_;}
std::shared_ptr<const XECStitchShape>XECStitchShapeCache::acquire(const XECStitchPlan&p,bool&hit){hit=false;if(!cacheable(p))return{};std::lock_guard lock(mutex_);uint64_t stamp=nextUseStampLocked();bool collision=false;for(auto&e:entries_){if(e.shape->shapeHash!=p.shapeHash)continue;if(!xecStitchShapeEquivalent(*e.shape,p)){collision=true;continue;}e.lastUse=stamp;++hits_;hit=true;return e.shape;}++misses_;if(collision)++hashCollisions_;std::shared_ptr<const XECStitchShape>s;try{s=makeShape(p);}catch(...){return{};}if(!capacity_)return s;if(entries_.size()<capacity_){try{entries_.push_back({s,stamp});}catch(...){return s;}return s;}auto victim=std::min_element(entries_.begin(),entries_.end(),[](const Entry&a,const Entry&b){return a.lastUse<b.lastUse;});if(victim!=entries_.end()){*victim={s,stamp};++evictions_;}return s;}
XECStitchCacheStats XECStitchShapeCache::stats()const{std::lock_guard lock(mutex_);return{.capacity=capacity_,.residentShapes=entries_.size(),.hits=hits_,.misses=misses_,.evictions=evictions_,.hashCollisions=hashCollisions_};}
void XECStitchShapeCache::clear(){std::lock_guard lock(mutex_);entries_.clear();useClock_=hits_=misses_=evictions_=hashCollisions_=0;}
} // namespace mosaic::exec
