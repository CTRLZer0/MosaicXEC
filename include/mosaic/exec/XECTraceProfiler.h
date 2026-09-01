/*
 * Mosaic — XEC trace edge profiler
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <unordered_map>
#include <vector>
#include <mosaic/exec/XECBlock.h>
namespace mosaic::exec {
struct XECTraceEdgeKey{XECBlockKey from{};XECBlockKey to{};[[nodiscard]]bool operator==(const XECTraceEdgeKey&)const noexcept=default;};
struct XECTraceEdgeKeyHash{[[nodiscard]]size_t operator()(const XECTraceEdgeKey& key)const noexcept;};
struct XECTraceEdgeSnapshot{XECTraceEdgeKey key{};uint64_t executions=0;double confidence=0.0;};
struct XECTraceProfileConfig{size_t maxEdges=16384;uint64_t minimumEdgeSamples=8;double minimumConfidence=.80;size_t maximumTraceBlocks=8;};
class XECTraceProfiler{
public:explicit XECTraceProfiler(XECTraceProfileConfig config={});[[nodiscard]]bool recordTransition(XECBlockKey from,XECBlockKey to,uint64_t occurrences=1);[[nodiscard]]std::optional<XECTraceEdgeSnapshot> dominantSuccessor(XECBlockKey from)const;[[nodiscard]]std::vector<XECTraceEdgeSnapshot> snapshotEdges()const;[[nodiscard]]std::vector<XECBlockKey> selectTrace(XECBlockKey start)const;[[nodiscard]]bool eraseBlock(XECBlockKey block);void clear();[[nodiscard]]size_t edgeCount()const;
private:struct EdgeStats{uint64_t executions=0;uint64_t lastUse=0;};[[nodiscard]]uint64_t nextUseStampLocked();[[nodiscard]]std::optional<XECTraceEdgeSnapshot> dominantSuccessorLocked(XECBlockKey from)const;void evictOneLocked();XECTraceProfileConfig config_{};mutable std::shared_mutex mutex_;std::unordered_map<XECTraceEdgeKey,EdgeStats,XECTraceEdgeKeyHash> edges_;uint64_t useClock_=0;
};
} // namespace mosaic::exec
