/*
 * MosaicXEC — XEC trace edge profiler
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECTraceProfiler.h>
#include <mosaic/exec/XECCheckedArithmetic.h>
#include <algorithm>
#include <iterator>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
namespace mosaic::exec { namespace {
bool edgeKeyLess(const XECTraceEdgeKey&a,const XECTraceEdgeKey&b)noexcept{if(a.from.guestAddress!=b.from.guestAddress)return a.from.guestAddress<b.from.guestAddress;if(a.from.generation!=b.from.generation)return a.from.generation<b.from.generation;if(a.to.guestAddress!=b.to.guestAddress)return a.to.guestAddress<b.to.guestAddress;return a.to.generation<b.to.generation;}
}
size_t XECTraceEdgeKeyHash::operator()(const XECTraceEdgeKey&k)const noexcept{size_t m=XECBlockKeyHash{}(k.from);const size_t to=XECBlockKeyHash{}(k.to);m^=to+static_cast<size_t>(0x9e3779b97f4a7c15ULL)+(m<<6U)+(m>>2U);return m;}
XECTraceProfiler::XECTraceProfiler(XECTraceProfileConfig c):config_(c){if(!config_.maximumTraceBlocks)config_.maximumTraceBlocks=1;if(!(config_.minimumConfidence>=0.0&&config_.minimumConfidence<=1.0))config_.minimumConfidence=.80;if(config_.maxEdges)edges_.reserve(config_.maxEdges);}
uint64_t XECTraceProfiler::nextUseStampLocked(){if(useClock_!=std::numeric_limits<uint64_t>::max())return++useClock_;std::vector<std::pair<XECTraceEdgeKey,EdgeStats*>> order;order.reserve(edges_.size());for(auto&[k,s]:edges_)order.emplace_back(k,&s);std::sort(order.begin(),order.end(),[](const auto&l,const auto&r){return l.second->lastUse!=r.second->lastUse?l.second->lastUse<r.second->lastUse:edgeKeyLess(l.first,r.first);});uint64_t s=0;for(auto&e:order)e.second->lastUse=++s;useClock_=s;return++useClock_;}
void XECTraceProfiler::evictOneLocked(){if(edges_.empty())return;auto c=edges_.begin();for(auto i=std::next(edges_.begin());i!=edges_.end();++i)if(i->second.lastUse<c->second.lastUse||(i->second.lastUse==c->second.lastUse&&edgeKeyLess(i->first,c->first)))c=i;edges_.erase(c);}
bool XECTraceProfiler::recordTransition(XECBlockKey from,XECBlockKey to,uint64_t n){if(!n||!config_.maxEdges)return false;std::unique_lock lock(mutex_);XECTraceEdgeKey k{from,to};auto i=edges_.find(k);if(i!=edges_.end()){i->second.executions=xecSaturatingAdd<uint64_t>(i->second.executions,n);i->second.lastUse=nextUseStampLocked();return true;}if(edges_.size()>=config_.maxEdges)evictOneLocked();try{edges_.emplace(k,EdgeStats{n,nextUseStampLocked()});return true;}catch(...){return false;}}
std::optional<XECTraceEdgeSnapshot>XECTraceProfiler::dominantSuccessorLocked(XECBlockKey from)const{const XECTraceEdgeKey*best=nullptr;const EdgeStats*stats=nullptr;long double total=0;for(const auto&[k,s]:edges_){if(!(k.from==from))continue;total+=static_cast<long double>(s.executions);if(!stats||s.executions>stats->executions||(s.executions==stats->executions&&edgeKeyLess(k,*best))){best=&k;stats=&s;}}if(!best||!stats||total<=0||stats->executions<config_.minimumEdgeSamples)return std::nullopt;long double confidence=static_cast<long double>(stats->executions)/total;if(confidence<static_cast<long double>(config_.minimumConfidence))return std::nullopt;return XECTraceEdgeSnapshot{.key=*best,.executions=stats->executions,.confidence=static_cast<double>(confidence)};}
std::optional<XECTraceEdgeSnapshot>XECTraceProfiler::dominantSuccessor(XECBlockKey from)const{std::shared_lock lock(mutex_);return dominantSuccessorLocked(from);}
std::vector<XECTraceEdgeSnapshot>XECTraceProfiler::snapshotEdges()const{std::shared_lock lock(mutex_);std::unordered_map<XECBlockKey,long double,XECBlockKeyHash> totals;std::vector<XECTraceEdgeSnapshot> result;try{totals.reserve(edges_.size());result.reserve(edges_.size());for(const auto&[k,s]:edges_)totals[k.from]+=static_cast<long double>(s.executions);for(const auto&[k,s]:edges_){const auto total=totals[k.from];result.push_back({.key=k,.executions=s.executions,.confidence=total>0?static_cast<double>(static_cast<long double>(s.executions)/total):0.0});}std::sort(result.begin(),result.end(),[](const auto&l,const auto&r){return edgeKeyLess(l.key,r.key);});}catch(...){return{};}return result;}
std::vector<XECBlockKey>XECTraceProfiler::selectTrace(XECBlockKey start)const{std::shared_lock lock(mutex_);std::vector<XECBlockKey>trace;std::unordered_set<XECBlockKey,XECBlockKeyHash>visited;try{trace.reserve(config_.maximumTraceBlocks);visited.reserve(config_.maximumTraceBlocks);trace.push_back(start);visited.insert(start);while(trace.size()<config_.maximumTraceBlocks){auto s=dominantSuccessorLocked(trace.back());if(!s)break;auto next=s->key.to;if(!visited.insert(next).second)break;trace.push_back(next);}}catch(...){return{};}return trace;}
bool XECTraceProfiler::eraseBlock(XECBlockKey block){std::unique_lock lock(mutex_);bool erased=false;for(auto i=edges_.begin();i!=edges_.end();)if(i->first.from==block||i->first.to==block){i=edges_.erase(i);erased=true;}else++i;return erased;}
void XECTraceProfiler::clear(){std::unique_lock lock(mutex_);edges_.clear();useClock_=0;}
size_t XECTraceProfiler::edgeCount()const{std::shared_lock lock(mutex_);return edges_.size();}
} // namespace mosaic::exec
