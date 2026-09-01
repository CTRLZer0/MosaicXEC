/*
 * Mosaic — XEC memory hazard tracking
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <mosaic/exec/XIRMemoryFootprint.h>
namespace mosaic::exec {
class XECMemoryHazardTracker{
public:explicit XECMemoryHazardTracker(size_t maximumInFlight);XECMemoryHazardTracker(const XECMemoryHazardTracker&)=delete;XECMemoryHazardTracker&operator=(const XECMemoryHazardTracker&)=delete;
[[nodiscard]]bool reserve(uint64_t ticket,std::shared_ptr<const XIRMemoryFootprint> footprint,std::string& diagnostic);void release(uint64_t ticket)noexcept;void reset()noexcept;[[nodiscard]]size_t capacity()const noexcept{return entries_.size();}[[nodiscard]]size_t inFlightCount()const noexcept{return inFlightCount_;}[[nodiscard]]bool tracked(uint64_t ticket)const noexcept;
private:struct Entry{uint64_t ticket=0;std::shared_ptr<const XIRMemoryFootprint> footprint;};std::vector<Entry> entries_;size_t inFlightCount_=0;
};
} // namespace mosaic::exec
