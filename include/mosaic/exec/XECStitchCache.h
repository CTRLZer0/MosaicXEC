/*
 * Mosaic — XEC stitch-shape cache
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>
#include <mosaic/exec/XECStitchPlan.h>
namespace mosaic::exec {
struct XECStitchShape{uint64_t shapeHash=0;size_t descriptorBytes=0;std::vector<XECStitchStep>steps;bool readsMemory=false;bool writesMemory=false;bool writesPredicate=false;};
struct XECStitchCacheStats{size_t capacity=0;size_t residentShapes=0;uint64_t hits=0;uint64_t misses=0;uint64_t evictions=0;uint64_t hashCollisions=0;};
[[nodiscard]]bool xecStitchShapeEquivalent(const XECStitchShape& shape,const XECStitchPlan& plan)noexcept;
class XECStitchShapeCache{
public:explicit XECStitchShapeCache(size_t capacity=64);XECStitchShapeCache(const XECStitchShapeCache&)=delete;XECStitchShapeCache&operator=(const XECStitchShapeCache&)=delete;[[nodiscard]]std::shared_ptr<const XECStitchShape> acquire(const XECStitchPlan& plan,bool& cacheHit);[[nodiscard]]XECStitchCacheStats stats()const;void clear();
private:struct Entry{std::shared_ptr<const XECStitchShape>shape;uint64_t lastUse=0;};[[nodiscard]]uint64_t nextUseStampLocked()noexcept;size_t capacity_=0;std::vector<Entry>entries_;uint64_t useClock_=0,hits_=0,misses_=0,evictions_=0,hashCollisions_=0;mutable std::mutex mutex_;
};
} // namespace mosaic::exec
