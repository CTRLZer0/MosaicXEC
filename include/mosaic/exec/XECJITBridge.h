/*
 * Mosaic — XEC JIT compatibility C bridge
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum{MOSAIC_XEC_GUEST_PROT_NONE=0,MOSAIC_XEC_GUEST_PROT_READ=1U<<0U,MOSAIC_XEC_GUEST_PROT_WRITE=1U<<1U,MOSAIC_XEC_GUEST_PROT_EXEC=1U<<2U};
typedef struct MosaicXECJITMutation{uintptr_t base;size_t length;uint64_t previous_generation;uint64_t generation;}MosaicXECJITMutation;
typedef struct MosaicXECJITRegion{uintptr_t base;size_t length;uint8_t guest_protection;uint64_t generation;}MosaicXECJITRegion;
int MosaicXECJITActivate(void);void MosaicXECJITDeactivate(void);int MosaicXECJITIsActive(void);int MosaicXECJITRegister(void*base,size_t length,uint8_t guest_protection,MosaicXECJITMutation*mutation);int MosaicXECJITProtect(void*base,size_t length,uint8_t guest_protection,MosaicXECJITMutation*mutation);int MosaicXECJITMarkDirty(void*base,size_t length,MosaicXECJITMutation*mutation);int MosaicXECJITUnregister(void*base,size_t length);int MosaicXECJITLookup(const void*address,MosaicXECJITRegion*region);uint8_t MosaicXECJITHostProtection(uint8_t guest_protection);const char*MosaicXECJITLastError(void);
#ifdef __cplusplus
}
#endif
