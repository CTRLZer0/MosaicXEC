/*
 * MosaicXEC — dynamic binary translation frontend
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: guest decoder contracts and XIR handoff, intentionally independent
 * from Mosaic loader/process/status types.
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <mosaic/exec/XECTranslationCache.h>
namespace mosaic::dbt {
enum class DBTStatusCode:uint8_t{Ok=0,Unsupported,InvalidInput,InvalidXIR,Capacity,InternalError};
struct DBTStatus{DBTStatusCode code=DBTStatusCode::Ok;std::string message;[[nodiscard]]static DBTStatus ok(){return{};}[[nodiscard]]static DBTStatus error(DBTStatusCode code,std::string_view message){return{code,std::string(message)};}[[nodiscard]]explicit operator bool()const noexcept{return code==DBTStatusCode::Ok;}};
struct TranslatedBlock{uint64_t guestPC=0;uint32_t hostCodeSize=0;};
struct XIRTranslationRequest{uint64_t guestPC=0;uint64_t generation=0;std::span<const std::byte> guestCode;uint64_t fallthroughGuestAddress=0;};
struct XIRTranslatedBlock{exec::XECBlockKey key;std::shared_ptr<const exec::XIRTranslation> translation;};
class GuestBlockDecoder{public:virtual~GuestBlockDecoder()=default;[[nodiscard]]virtual DBTStatus decodeBlock(uint64_t guestPC,std::span<const std::byte> guestCode,std::vector<exec::XIRInstruction>& output)=0;};
class TranslationEngine{public:[[nodiscard]]DBTStatus translateBlock(uint64_t guestPC,TranslatedBlock& out);[[nodiscard]]DBTStatus translateToXIR(const XIRTranslationRequest& request,GuestBlockDecoder& decoder,exec::XECTranslationCache& cache,XIRTranslatedBlock& out);};
} // namespace mosaic::dbt
