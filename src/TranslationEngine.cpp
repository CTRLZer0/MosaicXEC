/*
 * MosaicXEC — dynamic binary translation frontend
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/dbt/TranslationEngine.h>
#include <exception>
#include <string>
#include <utility>
#include <vector>
#include <mosaic/exec/XIRAnalysis.h>
namespace mosaic::dbt { namespace {
const char*validationName(exec::XIRValidationError e)noexcept{switch(e){case exec::XIRValidationError::None:return"none";case exec::XIRValidationError::EmptyProgram:return"empty program";case exec::XIRValidationError::InvalidOpcode:return"invalid opcode";case exec::XIRValidationError::InvalidRegister:return"invalid register";case exec::XIRValidationError::InvalidBranchTarget:return"invalid branch target";}return"unknown validation error";}}
DBTStatus TranslationEngine::translateBlock(uint64_t guestPC,TranslatedBlock&out){out={guestPC,0};return DBTStatus::error(DBTStatusCode::Unsupported,"native guest ISA translation backend is not installed");}
DBTStatus TranslationEngine::translateToXIR(const XIRTranslationRequest&r,GuestBlockDecoder&decoder,exec::XECTranslationCache&cache,XIRTranslatedBlock&out){out={};const exec::XECBlockKey key{r.guestPC,r.generation};if(auto cached=cache.find(key)){out={key,std::move(cached)};return DBTStatus::ok();}if(r.guestCode.empty())return DBTStatus::error(DBTStatusCode::InvalidInput,"DBT request has no guest machine-code bytes");std::vector<exec::XIRInstruction>decoded;DBTStatus status;try{status=decoder.decodeBlock(r.guestPC,r.guestCode,decoded);}catch(const std::exception&){return DBTStatus::error(DBTStatusCode::InternalError,"guest block decoder threw an exception");}catch(...){return DBTStatus::error(DBTStatusCode::InternalError,"guest block decoder failed with a non-standard exception");}if(!status)return status;auto validation=exec::validateXIR(decoded);if(!validation.valid()){std::string message="decoder produced invalid XIR at instruction ";message+=std::to_string(validation.instructionIndex);message+=": ";message+=validationName(validation.error);return DBTStatus::error(DBTStatusCode::InvalidXIR,message);}std::string diagnostic;if(!cache.insert(key,decoded,diagnostic,{.fallthroughGuestAddress=r.fallthroughGuestAddress})){if(auto raced=cache.find(key)){out={key,std::move(raced)};return DBTStatus::ok();}std::string message="failed to cache decoded XIR";if(!diagnostic.empty()){message+=": ";message+=diagnostic;}return DBTStatus::error(DBTStatusCode::Capacity,message);}auto translation=cache.find(key);if(!translation)return DBTStatus::error(DBTStatusCode::InternalError,"XIR translation disappeared after cache insertion");out={key,std::move(translation)};return DBTStatus::ok();}
} // namespace mosaic::dbt
