/*
 * Mosaic — XEC JIT compatibility C bridge
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECJITBridge.h>
#include <mosaic/exec/XECVirtualJIT.h>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <string>
namespace {std::atomic<bool>gActive{false};std::shared_mutex gLifecycleMutex;mosaic::exec::XECVirtualJITRegistry gRegistry;thread_local std::string gLastError;
mosaic::exec::XECGuestProtection fromRaw(uint8_t raw)noexcept{using mosaic::exec::XECGuestProtection;XECGuestProtection p=XECGuestProtection::None;if(raw&MOSAIC_XEC_GUEST_PROT_READ)p=p|XECGuestProtection::Read;if(raw&MOSAIC_XEC_GUEST_PROT_WRITE)p=p|XECGuestProtection::Write;if(raw&MOSAIC_XEC_GUEST_PROT_EXEC)p=p|XECGuestProtection::Execute;return p;}
uint8_t toRaw(mosaic::exec::XECGuestProtection p)noexcept{using mosaic::exec::XECGuestProtection;uint8_t r=0;if(mosaic::exec::hasProtection(p,XECGuestProtection::Read))r|=MOSAIC_XEC_GUEST_PROT_READ;if(mosaic::exec::hasProtection(p,XECGuestProtection::Write))r|=MOSAIC_XEC_GUEST_PROT_WRITE;if(mosaic::exec::hasProtection(p,XECGuestProtection::Execute))r|=MOSAIC_XEC_GUEST_PROT_EXEC;return r;}
void exportMutation(const mosaic::exec::XECVirtualJITMutation&s,MosaicXECJITMutation*d)noexcept{if(d)*d={s.base,s.length,s.previousGeneration,s.generation};}
bool active(){if(gActive.load(std::memory_order_acquire))return true;gLastError="XEC JIT compatibility is inactive";return false;}}
extern "C" int MosaicXECJITActivate(void){std::unique_lock l(gLifecycleMutex);gActive.store(false,std::memory_order_release);gRegistry.clear();gLastError.clear();gActive.store(true,std::memory_order_release);return 1;}
extern "C" void MosaicXECJITDeactivate(void){std::unique_lock l(gLifecycleMutex);gActive.store(false,std::memory_order_release);gRegistry.clear();gLastError.clear();}
extern "C" int MosaicXECJITIsActive(void){return gActive.load(std::memory_order_acquire)?1:0;}
extern "C" int MosaicXECJITRegister(void*base,size_t length,uint8_t prot,MosaicXECJITMutation*m){std::shared_lock l(gLifecycleMutex);if(!active())return 0;gLastError.clear();mosaic::exec::XECVirtualJITMutation n;if(!gRegistry.registerRegion(reinterpret_cast<uintptr_t>(base),length,fromRaw(prot),n,gLastError))return 0;exportMutation(n,m);return 1;}
extern "C" int MosaicXECJITProtect(void*base,size_t length,uint8_t prot,MosaicXECJITMutation*m){std::shared_lock l(gLifecycleMutex);if(!active())return 0;gLastError.clear();mosaic::exec::XECVirtualJITMutation n;if(!gRegistry.protectRange(reinterpret_cast<uintptr_t>(base),length,fromRaw(prot),n,gLastError))return 0;exportMutation(n,m);return 1;}
extern "C" int MosaicXECJITMarkDirty(void*base,size_t length,MosaicXECJITMutation*m){std::shared_lock l(gLifecycleMutex);if(!active())return 0;gLastError.clear();mosaic::exec::XECVirtualJITMutation n;if(!gRegistry.markDirty(reinterpret_cast<uintptr_t>(base),length,n,gLastError))return 0;exportMutation(n,m);return 1;}
extern "C" int MosaicXECJITUnregister(void*base,size_t length){std::shared_lock l(gLifecycleMutex);if(!active())return 0;gLastError.clear();return gRegistry.unregisterRange(reinterpret_cast<uintptr_t>(base),length,gLastError)?1:0;}
extern "C" int MosaicXECJITLookup(const void*address,MosaicXECJITRegion*region){std::shared_lock l(gLifecycleMutex);if(!active()||!address||!region)return 0;auto f=gRegistry.lookup(reinterpret_cast<uintptr_t>(address));if(!f)return 0;*region={f->base,f->length,toRaw(f->guestProtection),f->generation};return 1;}
extern "C" uint8_t MosaicXECJITHostProtection(uint8_t guest){uint8_t host=guest&static_cast<uint8_t>(MOSAIC_XEC_GUEST_PROT_READ|MOSAIC_XEC_GUEST_PROT_WRITE);if(guest&MOSAIC_XEC_GUEST_PROT_EXEC)host|=MOSAIC_XEC_GUEST_PROT_READ;return host;}
extern "C" const char*MosaicXECJITLastError(void){return gLastError.c_str();}
