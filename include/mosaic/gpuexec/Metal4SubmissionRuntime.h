/*
 * MosaicXEC — Metal 4 XEC submission runtime
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace mosaic::gpuexec {

constexpr size_t kMetal4MaximumRetainedAllocationsPerDispatch = 8;

struct Metal4SubmissionTicket {
    uint64_t value = 0;
    size_t commandBufferCount = 0;
    [[nodiscard]] explicit operator bool() const noexcept { return value != 0; }
};

struct Metal4SubmissionSnapshot {
    bool available = false;
    bool deviceSupportsMetal4 = false;
    bool reusableCommandBuffers = false;
    bool reusableCommandAllocators = false;
    bool groupedCommit = false;
    bool indirectComputeSubmission = false;
    size_t slotCapacity = 0;
    size_t inFlightSlots = 0;
    uint64_t completedTicket = 0;
    std::string deviceName;
};

struct Metal4ICBSubmission {
    void* indirectCommandBuffer = nullptr;
    size_t commandStart = 0;
    size_t commandCount = 1;
    std::array<void*, kMetal4MaximumRetainedAllocationsPerDispatch> retainedAllocations{};
    size_t retainedAllocationCount = 0;
};

class Metal4SubmissionRuntime {
public:
    virtual ~Metal4SubmissionRuntime() = default;
    [[nodiscard]] virtual Metal4SubmissionSnapshot snapshot() const = 0;
    [[nodiscard]] virtual bool submitEmptyGroup(size_t commandBufferCount,
                                                Metal4SubmissionTicket& ticket,
                                                std::string& diagnostic) = 0;
    [[nodiscard]] virtual bool submitICBGroup(
        std::span<const Metal4ICBSubmission> submissions,
        Metal4SubmissionTicket& ticket,
        std::string& diagnostic) = 0;
    [[nodiscard]] virtual bool complete(Metal4SubmissionTicket ticket) const = 0;
    virtual void retireCompleted() = 0;
};

[[nodiscard]] std::unique_ptr<Metal4SubmissionRuntime> createMetal4SubmissionRuntime(
    size_t slotCapacity,
    std::string& diagnostic);

}  // namespace mosaic::gpuexec
