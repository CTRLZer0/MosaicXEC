/*
 * Mosaic — XEC trace materialization
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECTraceMaterializer.h>
#include <exception>
#include <memory>
#include <utility>
#include <vector>
namespace mosaic::exec {
XECTraceMaterializeResult materializeXECTrace(std::span<const XECBlockKey> candidate,const XECTranslationCache& translations,XECTracePlanLimits limits){XECTraceMaterializeResult result;if(candidate.empty()){result.error=XECTraceMaterializeError::EmptyCandidate;result.diagnostic="XEC trace materializer received an empty candidate";return result;}if(!limits.maxBlocks||candidate.size()>limits.maxBlocks){result.error=XECTraceMaterializeError::PlannerRejected;result.plannerError=XECTracePlanError::TooManyBlocks;result.diagnostic="XEC trace candidate exceeds the configured block limit";return result;}try{std::vector<std::shared_ptr<const XIRTranslation>>retained;std::vector<XECTraceSourceBlock>source;retained.reserve(candidate.size());source.reserve(candidate.size());for(size_t n=0;n<candidate.size();++n){auto key=candidate[n];auto translation=translations.find(key);if(!translation){result.error=XECTraceMaterializeError::MissingTranslation;result.diagnostic="XEC trace candidate references a missing translation generation";return result;}uint64_t fallthrough=translation->metadata.fallthroughGuestAddress;if(n+1<candidate.size()&&!fallthrough){result.error=XECTraceMaterializeError::MissingFallthroughProof;result.diagnostic="XEC trace translation metadata lacks a required fallthrough proof";return result;}retained.push_back(translation);source.push_back({.key=key,.program=translation->instructions,.fallthroughGuestAddress=fallthrough});}auto planned=buildXECTracePlan(source,limits);if(!planned.succeeded()){result.error=XECTraceMaterializeError::PlannerRejected;result.plannerError=planned.error;result.diagnostic=std::move(planned.diagnostic);return result;}result.plan=std::move(planned.plan);return result;}catch(...){result.plan={};result.error=XECTraceMaterializeError::AllocationFailure;result.diagnostic="XEC trace materialization could not retain bounded metadata";return result;}}
XECTraceMaterializeResult selectAndMaterializeXECTrace(const XECTraceProfiler& profiler,XECBlockKey start,const XECTranslationCache& translations,XECTracePlanLimits limits){auto candidate=profiler.selectTrace(start);if(candidate.empty()){XECTraceMaterializeResult r;r.error=XECTraceMaterializeError::EmptyCandidate;r.diagnostic="XEC trace profiler did not produce a materializable candidate";return r;}return materializeXECTrace(candidate,translations,limits);}
} // namespace mosaic::exec
