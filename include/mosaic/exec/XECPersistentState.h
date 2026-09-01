/*
 * MosaicXEC — persistent adaptive execution state
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Module: guest-neutral content identities and host-neutral persistence for
 * adaptive execution evidence. Storage ownership remains with the embedding host.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <mosaic/exec/XECAdaptiveScheduler.h>
#include <mosaic/exec/XECTraceProfiler.h>
#include <mosaic/exec/XIRAnalysis.h>

namespace mosaic::exec {

inline constexpr uint32_t kXECPersistentStateFormatVersion = 1;

/// Stable identity for learned execution knowledge. Runtime guest virtual
/// addresses and mapping generations are intentionally absent so the same code
/// can be recognized after ASLR, process restart or emulator remapping.
struct XECPersistentWorkloadIdentity {
    XECWorkloadKind kind = XECWorkloadKind::Block;
    uint64_t contentHash = 0;
    /// Stable caller-owned source identity used to distinguish separate blocks
    /// that lower to identical XIR. Typical DBT values are module-content hash
    /// mixed with guest RVA; emulators may use a stable ROM/image + block key.
    /// Zero explicitly opts into content-only identity within the domain.
    uint64_t sourceIdentityHash = 0;
    /// Frontend/embedding domain supplied by the caller (translator profile,
    /// bridge ABI domain, emulator core revision, etc.). Zero means generic XIR.
    uint64_t domainHash = 0;
    /// Caller-owned semantic epoch. Increment when identical XIR bytes no longer
    /// imply equivalent guest-visible behavior in the embedding domain.
    uint32_t semanticVersion = 1;

    [[nodiscard]] bool valid() const noexcept {
        return contentHash != 0 && semanticVersion != 0;
    }
    [[nodiscard]] bool operator==(const XECPersistentWorkloadIdentity&) const noexcept = default;
};

struct XECPersistentWorkloadIdentityHash {
    [[nodiscard]] size_t operator()(const XECPersistentWorkloadIdentity& key) const noexcept;
};

[[nodiscard]] XECPersistentWorkloadIdentity makeXECPersistentWorkloadIdentity(
    XECWorkloadKind kind,
    std::span<const XIRInstruction> program,
    uint64_t domainHash = 0,
    uint32_t semanticVersion = 1,
    uint64_t sourceIdentityHash = 0) noexcept;

/// Binds one stable block identity to the current process/emulator mapping.
struct XECPersistentBlockBinding {
    XECPersistentWorkloadIdentity identity{};
    XECBlockKey runtimeBlock{};
};

struct XECPersistentStateLimits {
    size_t maxRecords = 8192;
    size_t maxTransitions = 32768;
    size_t maxExecutionSamplesPerRecord = 64;
    size_t maxCompilationSamplesPerRecord = 16;
    size_t maxBlobBytes = 64U * 1024U * 1024U;
};

struct XECPersistentRestorePolicy {
    /// Historical hotness is useful for skipping cold warm-up, but capping it
    /// prevents old runs from permanently dominating current behavior.
    uint64_t maxRestoredExecutions = 4096;
    /// Cost samples are deliberately confidence-bounded on restore.
    uint64_t maxRestoredCostSamples = 16;
    /// Cost samples are performance evidence and normally device/runtime
    /// specific. Behavioral counters and trace topology remain portable.
    bool allowCrossEnvironmentCosts = false;
};

struct XECPersistentStateSnapshot {
    size_t recordCount = 0;
    size_t transitionCount = 0;
    size_t executionSampleCount = 0;
    size_t compilationSampleCount = 0;
};

/// In-memory knowledge store. It never opens files and never owns product cache
/// lifecycle; Mosaic, an emulator or another host can store serialize() output
/// wherever its own atomic/versioned cache policy requires.
class XECPersistentState {
public:
    explicit XECPersistentState(XECPersistentStateLimits limits = {});

    [[nodiscard]] bool capture(
        XECPersistentWorkloadIdentity identity,
        XECWorkloadKey runtimeKey,
        const XECAdaptiveScheduler& scheduler,
        uint64_t executionEnvironmentHash,
        std::string& diagnostic);

    [[nodiscard]] bool restore(
        XECPersistentWorkloadIdentity identity,
        XECWorkloadKey runtimeKey,
        XECAdaptiveScheduler& scheduler,
        uint64_t executionEnvironmentHash,
        const XECPersistentRestorePolicy& policy,
        std::string& diagnostic) const;

    /// Converts process-local edge telemetry into stable content-to-content
    /// transitions. Edges without complete bindings are deliberately ignored.
    [[nodiscard]] bool captureTransitions(
        std::span<const XECPersistentBlockBinding> bindings,
        const XECTraceProfiler& profiler,
        std::string& diagnostic);

    /// Replays stable transitions into a new runtime mapping. This is the trace
    /// equivalent of scheduler warm-start and survives ASLR/generation changes.
    [[nodiscard]] size_t restoreTransitions(
        std::span<const XECPersistentBlockBinding> bindings,
        XECTraceProfiler& profiler,
        std::string& diagnostic) const;

    [[nodiscard]] bool erase(XECPersistentWorkloadIdentity identity);
    void clear();

    [[nodiscard]] XECPersistentStateSnapshot snapshot() const;
    [[nodiscard]] XECPersistentStateLimits limits() const noexcept { return limits_; }

    [[nodiscard]] bool serialize(std::vector<std::byte>& blob,
                                 std::string& diagnostic) const;
    [[nodiscard]] static bool deserialize(
        std::span<const std::byte> blob,
        XECPersistentState& state,
        std::string& diagnostic,
        XECPersistentStateLimits limits = {});

private:
    struct Record {
        uint64_t executionEnvironmentHash = 0;
        XECAdaptiveSchedulerEvidence evidence{};
    };
    struct TransitionKey {
        XECPersistentWorkloadIdentity from{};
        XECPersistentWorkloadIdentity to{};
        [[nodiscard]] bool operator==(const TransitionKey&) const noexcept = default;
    };
    struct TransitionKeyHash {
        [[nodiscard]] size_t operator()(const TransitionKey& key) const noexcept;
    };

    XECPersistentStateLimits limits_{};
    std::unordered_map<XECPersistentWorkloadIdentity, Record,
                       XECPersistentWorkloadIdentityHash> records_;
    std::unordered_map<TransitionKey, uint64_t, TransitionKeyHash> transitions_;
};

}  // namespace mosaic::exec
