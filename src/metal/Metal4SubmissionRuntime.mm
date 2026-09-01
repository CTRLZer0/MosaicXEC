/*
 * MosaicXEC — Metal 4 XEC submission runtime
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <mosaic/exec/XECHostServices.h>
#include <mosaic/gpuexec/Metal4SubmissionRuntime.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

@interface MosaicXECMetal4Slot : NSObject
@property(nonatomic, strong) id<MTL4CommandAllocator> allocator;
@property(nonatomic, strong) id<MTL4CommandBuffer> commandBuffer;
@property(nonatomic, strong) id<MTLResidencySet> residencySet;
@property(nonatomic, strong, nullable) id<MTLIndirectCommandBuffer> indirectCommandBuffer;
@property(nonatomic, strong, nullable) NSArray<id<MTLAllocation>>* retainedAllocations;
@property(nonatomic, assign) uint64_t ticket;
@end
@implementation MosaicXECMetal4Slot
@end

namespace mosaic::gpuexec {
namespace {
constexpr size_t kMaximumMetal4SubmissionSlots = 4096;

[[nodiscard]] std::string deviceName(id<MTLDevice> device) {
    if (device == nil || device.name == nil) return {};
    const char* name = device.name.UTF8String;
    return name == nullptr ? std::string{} : std::string(name);
}

[[nodiscard]] id<MTLDevice> resolveDevice() {
    if (void* hostDevice = exec::xecHostMetalDevice(); hostDevice != nullptr)
        return (__bridge id<MTLDevice>)hostDevice;
    return MTLCreateSystemDefaultDevice();
}

[[nodiscard]] bool rangeFitsNSUInteger(size_t start, size_t count) noexcept {
    if (count == 0) return false;
    constexpr size_t maxValue = static_cast<size_t>(std::numeric_limits<NSUInteger>::max());
    return start <= maxValue && count <= maxValue - start;
}

class AppleMetal4SubmissionRuntime final : public Metal4SubmissionRuntime {
public:
    explicit AppleMetal4SubmissionRuntime(size_t slotCapacity) {
        if (slotCapacity == 0 || slotCapacity > kMaximumMetal4SubmissionSlots) {
            diagnostic_ = "Metal 4 XEC slot capacity is outside supported limits";
            return;
        }
        if (@available(macOS 26.0, iOS 26.0, *)) {
            device_ = resolveDevice();
            if (device_ == nil) {
                diagnostic_ = "Metal 4 XEC has no usable Metal device";
                return;
            }
            if (![device_ supportsFamily:MTLGPUFamilyMetal4]) {
                diagnostic_ = "current Metal device does not report MTLGPUFamilyMetal4";
                return;
            }
            queue_ = [device_ newMTL4CommandQueue];
            completionEvent_ = [device_ newSharedEvent];
            if (queue_ == nil || completionEvent_ == nil) {
                diagnostic_ = "failed to create Metal 4 queue or shared completion event";
                return;
            }
            slots_ = [NSMutableArray arrayWithCapacity:slotCapacity];
            for (size_t index = 0; index < slotCapacity; ++index) {
                id<MTL4CommandAllocator> allocator = [device_ newCommandAllocator];
                id<MTL4CommandBuffer> commandBuffer = [device_ newCommandBuffer];
                MTLResidencySetDescriptor* residencyDescriptor = [[MTLResidencySetDescriptor alloc] init];
                residencyDescriptor.initialCapacity = kMetal4MaximumRetainedAllocationsPerDispatch + 1;
                NSError* residencyError = nil;
                id<MTLResidencySet> residencySet = [device_ newResidencySetWithDescriptor:residencyDescriptor error:&residencyError];
                if (allocator == nil || commandBuffer == nil || residencySet == nil) {
                    [slots_ removeAllObjects];
                    if (residencySet == nil && residencyError.localizedDescription != nil) {
                        const char* text = residencyError.localizedDescription.UTF8String;
                        diagnostic_ = text == nullptr ? "failed to create Metal 4 XEC residency set" : std::string(text);
                    } else {
                        diagnostic_ = "failed to allocate Metal 4 command/ring resources";
                    }
                    return;
                }
                [queue_ addResidencySet:residencySet];
                MosaicXECMetal4Slot* slot = [[MosaicXECMetal4Slot alloc] init];
                slot.allocator = allocator;
                slot.commandBuffer = commandBuffer;
                slot.residencySet = residencySet;
                slot.ticket = 0;
                [slots_ addObject:slot];
            }
            ready_ = slots_.count == slotCapacity;
            if (!ready_) diagnostic_ = "Metal 4 XEC submission ring is incomplete";
        } else {
            diagnostic_ = "Metal 4 XEC submission requires macOS/iOS 26 or newer";
        }
    }

    [[nodiscard]] bool ready() const noexcept { return ready_; }
    [[nodiscard]] const std::string& diagnostic() const noexcept { return diagnostic_; }

    [[nodiscard]] Metal4SubmissionSnapshot snapshot() const override {
        std::lock_guard lock(mutex_);
        size_t inFlight = 0;
        for (MosaicXECMetal4Slot* slot in slots_) if (slot.ticket != 0) ++inFlight;
        return {.available=ready_,.deviceSupportsMetal4=ready_,.reusableCommandBuffers=ready_,.reusableCommandAllocators=ready_,.groupedCommit=ready_,.indirectComputeSubmission=ready_,.slotCapacity=static_cast<size_t>(slots_.count),.inFlightSlots=inFlight,.completedTicket=completionEvent_==nil?0:completionEvent_.signaledValue,.deviceName=deviceName(device_)};
    }

    [[nodiscard]] bool submitEmptyGroup(size_t commandBufferCount, Metal4SubmissionTicket& ticket, std::string& diagnostic) override {
        std::lock_guard lock(mutex_); ticket={}; diagnostic.clear();
        if (!validateSubmissionCountLocked(commandBufferCount, diagnostic)) return false;
        retireCompletedLocked(); auto selected=selectFreeSlotsLocked(commandBufferCount, diagnostic); if(selected.empty()) return false;
        std::vector<id<MTL4CommandBuffer>> commandBuffers; try{commandBuffers.reserve(selected.size());}catch(...){diagnostic="failed to allocate Metal 4 grouped-submit metadata";return false;}
        for (MosaicXECMetal4Slot* slot:selected){[slot.commandBuffer beginCommandBufferWithAllocator:slot.allocator];[slot.commandBuffer endCommandBuffer];commandBuffers.push_back(slot.commandBuffer);} return commitGroupLocked(selected,commandBuffers,ticket,diagnostic);
    }

    [[nodiscard]] bool submitICBGroup(std::span<const Metal4ICBSubmission> submissions, Metal4SubmissionTicket& ticket, std::string& diagnostic) override {
        std::lock_guard lock(mutex_); ticket={}; diagnostic.clear(); if(!validateSubmissionCountLocked(submissions.size(),diagnostic)) return false;
        for(const auto& submission:submissions){if(submission.indirectCommandBuffer==nullptr){diagnostic="Metal 4 XEC ICB submission is missing an indirect command buffer";return false;}if(!rangeFitsNSUInteger(submission.commandStart,submission.commandCount)){diagnostic="Metal 4 XEC ICB command range is invalid";return false;}if(submission.retainedAllocationCount>kMetal4MaximumRetainedAllocationsPerDispatch){diagnostic="Metal 4 XEC retained-allocation count exceeds contract capacity";return false;}}
        retireCompletedLocked(); auto selected=selectFreeSlotsLocked(submissions.size(),diagnostic); if(selected.empty()) return false;
        std::vector<id<MTL4CommandBuffer>> commandBuffers; try{commandBuffers.reserve(selected.size());}catch(...){diagnostic="failed to allocate Metal 4 ICB grouped-submit metadata";return false;}
        size_t encodedCount=0; for(size_t index=0;index<selected.size();++index){auto* slot=selected[index];if(!encodeICBLocked(slot,submissions[index],diagnostic)){rollbackUnsubmittedSlotsLocked(selected,encodedCount+1);return false;}++encodedCount;commandBuffers.push_back(slot.commandBuffer);} return commitGroupLocked(selected,commandBuffers,ticket,diagnostic);
    }

    [[nodiscard]] bool complete(Metal4SubmissionTicket ticket) const override { if(!ticket||completionEvent_==nil)return false;std::lock_guard lock(mutex_);return completionEvent_.signaledValue>=ticket.value; }
    void retireCompleted() override { std::lock_guard lock(mutex_);retireCompletedLocked(); }

private:
    [[nodiscard]] bool validateSubmissionCountLocked(size_t count,std::string& diagnostic) const {if(!ready_){diagnostic=diagnostic_;return false;}if(count==0||count>slots_.count){diagnostic="Metal 4 grouped submission count is outside ring capacity";return false;}if(nextTicket_==0||nextTicket_==std::numeric_limits<uint64_t>::max()){diagnostic="Metal 4 submission ticket space exhausted";return false;}return true;}
    [[nodiscard]] std::vector<MosaicXECMetal4Slot*> selectFreeSlotsLocked(size_t count,std::string& diagnostic) const {std::vector<MosaicXECMetal4Slot*> selected;try{selected.reserve(count);}catch(...){diagnostic="failed to allocate Metal 4 slot-selection metadata";return{};}for(MosaicXECMetal4Slot* slot in slots_){if(slot.ticket!=0)continue;selected.push_back(slot);if(selected.size()==count)break;}if(selected.size()!=count){diagnostic="Metal 4 XEC submission ring has insufficient retired slots";return{};}return selected;}
    [[nodiscard]] bool encodeICBLocked(MosaicXECMetal4Slot* slot,const Metal4ICBSubmission& submission,std::string& diagnostic){id<MTLIndirectCommandBuffer> icb=(__bridge id<MTLIndirectCommandBuffer>)submission.indirectCommandBuffer;if(icb==nil){diagnostic="Metal 4 XEC ICB bridge produced nil";return false;}NSMutableArray<id<MTLAllocation>>* allocations=[NSMutableArray arrayWithCapacity:submission.retainedAllocationCount+1];[allocations addObject:icb];for(size_t index=0;index<submission.retainedAllocationCount;++index){void* opaque=submission.retainedAllocations[index];if(opaque==nullptr){diagnostic="Metal 4 XEC retained allocation contains null";return false;}id<MTLAllocation> allocation=(__bridge id<MTLAllocation>)opaque;if(allocation==nil){diagnostic="Metal 4 XEC allocation bridge produced nil";return false;}[allocations addObject:allocation];}[slot.residencySet removeAllAllocations];[slot.residencySet commit];for(id<MTLAllocation> allocation in allocations)[slot.residencySet addAllocation:allocation];[slot.residencySet commit];[slot.commandBuffer beginCommandBufferWithAllocator:slot.allocator];id<MTL4ComputeCommandEncoder> encoder=[slot.commandBuffer computeCommandEncoder];if(encoder==nil){[slot.commandBuffer endCommandBuffer];diagnostic="failed to create Metal 4 XEC compute encoder";return false;}[encoder executeCommandsInBuffer:icb withRange:NSMakeRange(static_cast<NSUInteger>(submission.commandStart),static_cast<NSUInteger>(submission.commandCount))];[encoder endEncoding];[slot.commandBuffer endCommandBuffer];slot.indirectCommandBuffer=icb;slot.retainedAllocations=[allocations copy];return true;}
    [[nodiscard]] bool commitGroupLocked(const std::vector<MosaicXECMetal4Slot*>& selected,const std::vector<id<MTL4CommandBuffer>>& commandBuffers,Metal4SubmissionTicket& ticket,std::string& diagnostic){if(selected.empty()||commandBuffers.size()!=selected.size()){diagnostic="Metal 4 XEC commit metadata is inconsistent";return false;}const uint64_t ticketValue=nextTicket_++;for(auto* slot:selected)slot.ticket=ticketValue;[queue_ commit:commandBuffers.data() count:commandBuffers.size()];[queue_ signalEvent:completionEvent_ value:ticketValue];ticket={.value=ticketValue,.commandBufferCount=commandBuffers.size()};return true;}
    void rollbackUnsubmittedSlotsLocked(const std::vector<MosaicXECMetal4Slot*>& selected,size_t encodedCount) noexcept {const size_t count=std::min(encodedCount,selected.size());for(size_t index=0;index<count;++index){auto* slot=selected[index];[slot.allocator reset];[slot.residencySet removeAllAllocations];[slot.residencySet commit];slot.indirectCommandBuffer=nil;slot.retainedAllocations=nil;slot.ticket=0;}}
    void retireCompletedLocked(){if(completionEvent_==nil)return;const uint64_t completed=completionEvent_.signaledValue;for(MosaicXECMetal4Slot* slot in slots_){if(slot.ticket==0||slot.ticket>completed)continue;[slot.allocator reset];[slot.residencySet removeAllAllocations];[slot.residencySet commit];slot.indirectCommandBuffer=nil;slot.retainedAllocations=nil;slot.ticket=0;}}

    id<MTLDevice> device_=nil;id<MTL4CommandQueue> queue_=nil;id<MTLSharedEvent> completionEvent_=nil;NSMutableArray<MosaicXECMetal4Slot*>* slots_=nil;uint64_t nextTicket_=1;mutable std::mutex mutex_;std::string diagnostic_;bool ready_=false;
};
}

std::unique_ptr<Metal4SubmissionRuntime> createMetal4SubmissionRuntime(size_t slotCapacity,std::string& diagnostic){diagnostic.clear();try{auto runtime=std::make_unique<AppleMetal4SubmissionRuntime>(slotCapacity);if(!runtime->ready()){diagnostic=runtime->diagnostic();return nullptr;}return runtime;}catch(...){diagnostic="failed to allocate Metal 4 XEC submission runtime";return nullptr;}}

}  // namespace mosaic::gpuexec
