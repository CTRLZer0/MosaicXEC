/*
 * Mosaic — XEC in-flight ownership
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>
namespace mosaic::exec {
struct XECInFlightAccess{bool readsMemory=false;bool writesMemory=false;};
class XECInFlightOwnership{
public:explicit XECInFlightOwnership(size_t contextCount);XECInFlightOwnership(const XECInFlightOwnership&)=delete;XECInFlightOwnership&operator=(const XECInFlightOwnership&)=delete;
[[nodiscard]]bool reserve(uint64_t ticket,std::span<const uint32_t> contexts,XECInFlightAccess access,std::string& diagnostic);void release(uint64_t ticket,std::span<const uint32_t> contexts,XECInFlightAccess access)noexcept;void reset()noexcept;
[[nodiscard]]size_t contextCount()const noexcept{return owners_.size();}[[nodiscard]]size_t ownedContextCount()const noexcept{return ownedContextCount_;}[[nodiscard]]size_t memoryReaderCount()const noexcept{return memoryReaderCount_;}[[nodiscard]]uint64_t memoryWriterTicket()const noexcept{return memoryWriterTicket_;}[[nodiscard]]uint64_t owner(size_t contextIndex)const noexcept;
private:void advanceValidationEpoch()noexcept;std::vector<uint64_t> owners_;std::vector<uint64_t> validationStamps_;size_t ownedContextCount_=0;size_t memoryReaderCount_=0;uint64_t memoryWriterTicket_=0;uint64_t validationEpoch_=0;
};
} // namespace mosaic::exec
