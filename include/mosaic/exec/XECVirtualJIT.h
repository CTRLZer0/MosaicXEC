/*
 * Mosaic — XEC Virtual JIT regions
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: platform-neutral metadata model for guest dynamic-code caches. Guest
 * execute permission is logical; host mappings remain data/RW-NX for XEC.
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <string>
#include <vector>
namespace mosaic::exec {
enum class XECGuestProtection:uint8_t{None=0,Read=1U<<0U,Write=1U<<1U,Execute=1U<<2U};
[[nodiscard]]constexpr XECGuestProtection operator|(XECGuestProtection a,XECGuestProtection b)noexcept{return static_cast<XECGuestProtection>(static_cast<uint8_t>(a)|static_cast<uint8_t>(b));}
[[nodiscard]]constexpr XECGuestProtection operator&(XECGuestProtection a,XECGuestProtection b)noexcept{return static_cast<XECGuestProtection>(static_cast<uint8_t>(a)&static_cast<uint8_t>(b));}
[[nodiscard]]constexpr bool hasProtection(XECGuestProtection a,XECGuestProtection b)noexcept{return static_cast<uint8_t>(a&b)!=0;}
struct XECVirtualJITLimits{size_t maxRegions=4096;size_t maxTotalBytes=512ULL*1024ULL*1024ULL;};
struct XECVirtualJITRegion{uintptr_t base=0;size_t length=0;XECGuestProtection guestProtection=XECGuestProtection::None;uint64_t generation=0;[[nodiscard]]uintptr_t end()const noexcept{return base+length;}[[nodiscard]]bool logicallyExecutable()const noexcept{return hasProtection(guestProtection,XECGuestProtection::Execute);}[[nodiscard]]bool logicallyWritable()const noexcept{return hasProtection(guestProtection,XECGuestProtection::Write);}};
struct XECVirtualJITMutation{uintptr_t base=0;size_t length=0;uint64_t previousGeneration=0;uint64_t generation=0;};
class XECVirtualJITRegistry{
public:explicit XECVirtualJITRegistry(XECVirtualJITLimits limits={});XECVirtualJITRegistry(const XECVirtualJITRegistry&)=delete;XECVirtualJITRegistry&operator=(const XECVirtualJITRegistry&)=delete;
[[nodiscard]]bool registerRegion(uintptr_t base,size_t length,XECGuestProtection protection,XECVirtualJITMutation& mutation,std::string& diagnostic);[[nodiscard]]bool protectRange(uintptr_t base,size_t length,XECGuestProtection protection,XECVirtualJITMutation& mutation,std::string& diagnostic);[[nodiscard]]bool markDirty(uintptr_t base,size_t length,XECVirtualJITMutation& mutation,std::string& diagnostic);[[nodiscard]]bool unregisterRange(uintptr_t base,size_t length,std::string& diagnostic);void clear();[[nodiscard]]std::optional<XECVirtualJITRegion> lookup(uintptr_t address)const;[[nodiscard]]std::vector<XECVirtualJITRegion> snapshot()const;[[nodiscard]]size_t totalBytes()const;[[nodiscard]]size_t regionCount()const;
private:[[nodiscard]]static bool checkedEnd(uintptr_t base,size_t length,uintptr_t& end)noexcept;[[nodiscard]]bool allocateGeneration(uint64_t& generation,std::string& diagnostic)noexcept;[[nodiscard]]bool findContainingRegionLocked(uintptr_t base,uintptr_t end,size_t& index)const noexcept;void coalesceLocked();XECVirtualJITLimits limits_;mutable std::shared_mutex mutex_;std::vector<XECVirtualJITRegion> regions_;size_t totalBytes_=0;uint64_t nextGeneration_=1;
};
} // namespace mosaic::exec
