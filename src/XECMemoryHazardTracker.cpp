/*
 * Mosaic — XEC memory hazard tracking
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECMemoryHazardTracker.h>
#include <algorithm>
namespace mosaic::exec {
XECMemoryHazardTracker::XECMemoryHazardTracker(size_t maximumInFlight):entries_(maximumInFlight){}
bool XECMemoryHazardTracker::reserve(uint64_t ticket,std::shared_ptr<const XIRMemoryFootprint> footprint,std::string& diagnostic){diagnostic.clear();if(!ticket){diagnostic="XEC memory-hazard ticket zero is reserved";return false;}if(!footprint){diagnostic="XEC memory-hazard reservation requires a footprint";return false;}if(tracked(ticket)){diagnostic="XEC memory-hazard ticket is already tracked";return false;}if(!footprint->readsMemory()&&!footprint->writesMemory())return true;for(const auto&e:entries_)if(e.ticket&&e.footprint&&xirMemoryFootprintsConflict(*footprint,*e.footprint)){diagnostic="XEC guest-memory footprint conflicts with in-flight work";return false;}for(auto&e:entries_)if(!e.ticket){e.ticket=ticket;e.footprint=std::move(footprint);++inFlightCount_;return true;}diagnostic="XEC memory-hazard tracker reached its in-flight capacity";return false;}
void XECMemoryHazardTracker::release(uint64_t ticket)noexcept{if(!ticket)return;for(auto&e:entries_)if(e.ticket==ticket){e.ticket=0;e.footprint.reset();if(inFlightCount_)--inFlightCount_;return;}}
void XECMemoryHazardTracker::reset()noexcept{for(auto&e:entries_){e.ticket=0;e.footprint.reset();}inFlightCount_=0;}
bool XECMemoryHazardTracker::tracked(uint64_t ticket)const noexcept{return ticket&&std::any_of(entries_.begin(),entries_.end(),[&](const auto&e){return e.ticket==ticket;});}
} // namespace mosaic::exec
