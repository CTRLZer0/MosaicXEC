/*
 * MosaicXEC — Metal execution backend
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: public persistent Metal execution contract. Portable XIR and machine
 * state remain in mosaic::exec so CPU and accelerator tiers share one ABI.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include <mosaic/exec/XECBackend.h>
#include <mosaic/exec/XIR.h>

namespace mosaic::gpuexec {

using Opcode = exec::XIROpcode;
using MicroOp = exec::XIRInstruction;
using ExecutionStatus = exec::XECStatus;
using MachineState = exec::XECMachineState;
using RunResult = exec::XECExecutionResult;
using HotBlockHandle = uint64_t;

struct MetalSubmissionCapabilities {
    bool classicMetal = false;
    bool metal3Family = false;
    bool metal4API = false;
    bool metal4Family = false;
    bool classicXECSubmission = false;
    bool metal4XECSubmission = false;
    bool groupedCommit = false;
    bool reusableCommandBuffers = false;
    bool reusableCommandAllocators = false;
};

struct Capabilities {
    bool available = false;
    bool runtimeMetalCompilation = false;
    bool asynchronousCompilation = false;
    /// Shared-storage resources are available to both CPU and GPU. This does
    /// not imply the processors use the same physical memory on discrete GPUs.
    bool sharedStorage = false;
    /// True only when the selected GPU reports a unified CPU/GPU memory model.
    /// Schedulers may use this to avoid assuming zero-copy economics on a
    /// discrete GPU merely because shared storage is API-accessible.
    bool unifiedMemory = false;
    bool sharedEvents = false;
    bool batchedDispatch = false;
    bool hotBlockCompilation = false;
    bool registerDataflow = false;
    bool indirectCompute = false;
    bool dynamicFunctions = false;
    bool residencySets = false;
    std::string deviceName;
    MetalSubmissionCapabilities submission{};
};

[[nodiscard]] Capabilities queryGPUExecutionCapabilities();

struct SessionDescriptor {
    size_t maxProgramInstructions = 0;
    size_t guestMemoryBytes = 0;
    size_t contextCount = 1;
    size_t maxInFlightBatches = 3;
    size_t maxHotBlocks = 1024;
    size_t maxResidentHotBlockInstructions = 1U << 20U;
};

struct SessionSnapshot {
    size_t programInstructions = 0;
    size_t guestMemoryBytes = 0;
    size_t contextCount = 0;
    size_t hotBlockCount = 0;
    size_t compilingHotBlockCount = 0;
    size_t inFlightBatches = 0;
    bool programWritesMemory = false;
    uint64_t programGeneration = 0;
    uint64_t memoryGeneration = 0;
    uint64_t stateGeneration = 0;
};

enum class HotBlockState : uint8_t { Missing = 0, Compiling, Ready, Failed };

struct HotBlockSnapshot {
    HotBlockHandle handle = 0;
    HotBlockState state = HotBlockState::Missing;
    size_t instructionCount = 0;
    bool readsMemory = false;
    bool writesMemory = false;
    bool dataflowParallel = false;
    uint32_t threadgroupWidth = 1;
    std::string diagnostic;
};

struct SubmissionTicket {
    uint64_t value = 0;
    size_t contextCount = 0;
    [[nodiscard]] explicit operator bool() const noexcept { return value != 0; }
};

struct SubmissionMetrics {
    uint64_t endToEndNanoseconds = 0;
    uint64_t submissionNanoseconds = 0;
    uint64_t queueNanoseconds = 0;
    uint64_t gpuNanoseconds = 0;
    size_t submittedContexts = 0;
    size_t dispatchCapacity = 0;
};

class GPUExecutionSession {
public:
    virtual ~GPUExecutionSession() = default;
    [[nodiscard]] virtual bool setProgram(std::span<const MicroOp>, std::string&) = 0;
    [[nodiscard]] virtual bool writeMemory(size_t, std::span<const std::byte>) = 0;
    [[nodiscard]] virtual bool readMemory(size_t, std::span<std::byte>) const = 0;
    [[nodiscard]] virtual bool writeState(size_t, const MachineState&) = 0;
    [[nodiscard]] virtual bool readState(size_t, MachineState&) const = 0;
    [[nodiscard]] virtual bool resetState(size_t) = 0;
    [[nodiscard]] virtual RunResult run(size_t, uint64_t) = 0;

    [[nodiscard]] virtual bool prepareHotBlock(std::span<const MicroOp>, HotBlockHandle&, std::string& diagnostic) {
        diagnostic = "Metal hot-block compilation is unavailable"; return false;
    }
    [[nodiscard]] virtual bool prepareRegisterDataflowBlock(std::span<const MicroOp>, HotBlockHandle&, std::string& diagnostic) {
        diagnostic = "Metal register-dataflow compilation is unavailable"; return false;
    }
    [[nodiscard]] virtual bool prepareStitchedBlock(std::span<const MicroOp>, HotBlockHandle&, std::string& diagnostic) {
        diagnostic = "Metal function-stitching compilation is unavailable"; return false;
    }
    [[nodiscard]] virtual HotBlockSnapshot hotBlockSnapshot(HotBlockHandle handle) const { return {.handle=handle}; }
    [[nodiscard]] virtual bool submitHotBlock(HotBlockHandle, std::span<const uint32_t>, SubmissionTicket& ticket, std::string& diagnostic) {
        ticket={}; diagnostic="Metal hot-block batch submission is unavailable"; return false;
    }
    [[nodiscard]] virtual bool submitHotBlockWithBackend(HotBlockHandle handle, std::span<const uint32_t> contexts,
        exec::XECSubmissionBackend backend, SubmissionTicket& ticket, std::string& diagnostic) {
        if (backend == exec::XECSubmissionBackend::ClassicMetal)
            return submitHotBlock(handle, contexts, ticket, diagnostic);
        ticket={}; diagnostic=backend==exec::XECSubmissionBackend::Metal4
            ? "Metal 4 XEC submission is unavailable" : "CPU is not a Metal submission backend";
        return false;
    }
    [[nodiscard]] virtual bool submissionComplete(SubmissionTicket) const { return false; }
    [[nodiscard]] virtual bool submissionDiagnostic(SubmissionTicket, std::string& diagnostic) const {
        diagnostic="Metal hot-block batch submission is unavailable"; return false;
    }
    [[nodiscard]] virtual bool submissionMetrics(SubmissionTicket, SubmissionMetrics& metrics) const {
        metrics={}; return false;
    }
    [[nodiscard]] virtual SessionSnapshot snapshot() const = 0;
};

[[nodiscard]] std::unique_ptr<GPUExecutionSession> createGPUExecutionSession(
    const SessionDescriptor& descriptor, std::string& diagnostic);

class GPUExecutionEngine {
public:
    [[nodiscard]] Capabilities capabilities() const { return queryGPUExecutionCapabilities(); }
    [[nodiscard]] std::unique_ptr<GPUExecutionSession> createSession(
        const SessionDescriptor& descriptor, std::string& diagnostic) const {
        return createGPUExecutionSession(descriptor, diagnostic);
    }
    [[nodiscard]] static std::unique_ptr<GPUExecutionEngine> create() {
        return std::make_unique<GPUExecutionEngine>();
    }
};

}  // namespace mosaic::gpuexec
