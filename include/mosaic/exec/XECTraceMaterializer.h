/*
 * Mosaic — XEC trace materialization
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <mosaic/exec/XECTracePlanner.h>
#include <mosaic/exec/XECTraceProfiler.h>
#include <mosaic/exec/XECTranslationCache.h>
namespace mosaic::exec {
enum class XECTraceMaterializeError:uint8_t{None=0,EmptyCandidate,MissingTranslation,MissingFallthroughProof,PlannerRejected,AllocationFailure};
struct XECTraceMaterializeResult{XECTraceMaterializeError error=XECTraceMaterializeError::None;XECTracePlanError plannerError=XECTracePlanError::None;XECTracePlan plan;std::string diagnostic;[[nodiscard]]bool succeeded()const noexcept{return error==XECTraceMaterializeError::None;}};
[[nodiscard]]XECTraceMaterializeResult materializeXECTrace(std::span<const XECBlockKey> candidate,const XECTranslationCache& translations,XECTracePlanLimits limits={});
[[nodiscard]]XECTraceMaterializeResult selectAndMaterializeXECTrace(const XECTraceProfiler& profiler,XECBlockKey start,const XECTranslationCache& translations,XECTracePlanLimits limits={});
} // namespace mosaic::exec
