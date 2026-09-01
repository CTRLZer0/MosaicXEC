/*
 * MosaicXEC — persistent adaptive execution state
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECPersistentState.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace mosaic::exec {
namespace {

constexpr uint8_t kMagic[4] = {'X', 'E', 'C', 'K'};

[[nodiscard]] size_t mixHash(size_t seed, size_t value) noexcept {
    return seed ^ (value + static_cast<size_t>(0x9e3779b97f4a7c15ULL) +
                   (seed << 6U) + (seed >> 2U));
}

[[nodiscard]] bool validKind(XECWorkloadKind kind) noexcept {
    return kind == XECWorkloadKind::Block || kind == XECWorkloadKind::Trace;
}

[[nodiscard]] bool validVariant(XECBackendVariant variant) noexcept {
    return variant == XECBackendVariant::CPU ||
           variant == XECBackendVariant::MetalHot ||
           variant == XECBackendVariant::MetalDataflow ||
           variant == XECBackendVariant::MetalStitched;
}

[[nodiscard]] bool validBackend(XECSubmissionBackend backend) noexcept {
    return backend == XECSubmissionBackend::CPU ||
           backend == XECSubmissionBackend::ClassicMetal ||
           backend == XECSubmissionBackend::Metal4;
}

[[nodiscard]] uint64_t fnv1a(std::span<const std::byte> bytes) noexcept {
    uint64_t hash = 1469598103934665603ULL;
    for (const auto byte : bytes) {
        hash ^= static_cast<uint8_t>(byte);
        hash *= 1099511628211ULL;
    }
    return hash;
}

void appendU8(std::vector<std::byte>& out, uint8_t value) {
    out.push_back(static_cast<std::byte>(value));
}

void appendU32(std::vector<std::byte>& out, uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        appendU8(out, static_cast<uint8_t>((value >> shift) & 0xffU));
}

void appendU64(std::vector<std::byte>& out, uint64_t value) {
    for (unsigned shift = 0; shift < 64; shift += 8)
        appendU8(out, static_cast<uint8_t>((value >> shift) & 0xffU));
}

void appendDouble(std::vector<std::byte>& out, double value) {
    appendU64(out, std::bit_cast<uint64_t>(value));
}

struct Reader {
    std::span<const std::byte> bytes;
    size_t offset = 0;

    [[nodiscard]] bool readU8(uint8_t& value) {
        if (offset >= bytes.size()) return false;
        value = static_cast<uint8_t>(bytes[offset++]);
        return true;
    }
    [[nodiscard]] bool readU32(uint32_t& value) {
        value = 0;
        for (unsigned shift = 0; shift < 32; shift += 8) {
            uint8_t byte = 0;
            if (!readU8(byte)) return false;
            value |= static_cast<uint32_t>(byte) << shift;
        }
        return true;
    }
    [[nodiscard]] bool readU64(uint64_t& value) {
        value = 0;
        for (unsigned shift = 0; shift < 64; shift += 8) {
            uint8_t byte = 0;
            if (!readU8(byte)) return false;
            value |= static_cast<uint64_t>(byte) << shift;
        }
        return true;
    }
    [[nodiscard]] bool readDouble(double& value) {
        uint64_t bits = 0;
        if (!readU64(bits)) return false;
        value = std::bit_cast<double>(bits);
        return std::isfinite(value) && value >= 0.0;
    }
};

[[nodiscard]] bool identityLess(const XECPersistentWorkloadIdentity& lhs,
                                const XECPersistentWorkloadIdentity& rhs) noexcept {
    if (lhs.kind != rhs.kind)
        return static_cast<uint8_t>(lhs.kind) < static_cast<uint8_t>(rhs.kind);
    if (lhs.contentHash != rhs.contentHash) return lhs.contentHash < rhs.contentHash;
    if (lhs.domainHash != rhs.domainHash) return lhs.domainHash < rhs.domainHash;
    return lhs.semanticVersion < rhs.semanticVersion;
}

void capProfilerEvidence(XECProfilerEvidence& evidence, uint64_t cap) noexcept {
    if (cap == 0) return;
    evidence.executionCount = std::min(evidence.executionCount, cap);
    evidence.cpuExecutions = std::min(evidence.cpuExecutions, cap);
    evidence.metalExecutions = std::min(evidence.metalExecutions, cap);
}

}  // namespace

size_t XECPersistentWorkloadIdentityHash::operator()(
    const XECPersistentWorkloadIdentity& key) const noexcept {
    size_t hash = static_cast<size_t>(key.contentHash);
    hash = mixHash(hash, static_cast<size_t>(key.domainHash));
    hash = mixHash(hash, static_cast<size_t>(key.semanticVersion));
    return mixHash(hash, static_cast<size_t>(key.kind));
}

XECPersistentWorkloadIdentity makeXECPersistentWorkloadIdentity(
    XECWorkloadKind kind,
    std::span<const XIRInstruction> program,
    uint64_t domainHash,
    uint32_t semanticVersion) noexcept {
    if (!validKind(kind) || program.empty() || semanticVersion == 0) return {};
    return {
        .kind = kind,
        .contentHash = hashXIRContent(program),
        .domainHash = domainHash,
        .semanticVersion = semanticVersion,
    };
}

XECPersistentState::XECPersistentState(XECPersistentStateLimits limits)
    : limits_(limits) {
    if (limits_.maxRecords == 0) limits_.maxRecords = 1;
    if (limits_.maxExecutionSamplesPerRecord == 0)
        limits_.maxExecutionSamplesPerRecord = 1;
    if (limits_.maxCompilationSamplesPerRecord == 0)
        limits_.maxCompilationSamplesPerRecord = 1;
    if (limits_.maxBlobBytes < 64) limits_.maxBlobBytes = 64;
    records_.reserve(std::min<size_t>(limits_.maxRecords, 1024));
}

bool XECPersistentState::capture(
    XECPersistentWorkloadIdentity identity,
    XECWorkloadKey runtimeKey,
    const XECAdaptiveScheduler& scheduler,
    uint64_t executionEnvironmentHash,
    std::string& diagnostic) {
    diagnostic.clear();
    if (!identity.valid() || identity.kind != runtimeKey.kind) {
        diagnostic = "persistent workload identity does not match runtime workload";
        return false;
    }
    const auto evidence = scheduler.snapshotEvidence(runtimeKey);
    if (!evidence.has_value()) {
        diagnostic = "runtime workload is not registered with the adaptive scheduler";
        return false;
    }
    if (evidence->costs.executionSamples.size() > limits_.maxExecutionSamplesPerRecord ||
        evidence->costs.compilationSamples.size() > limits_.maxCompilationSamplesPerRecord) {
        diagnostic = "adaptive evidence exceeds persistent record limits";
        return false;
    }
    if (!records_.contains(identity) && records_.size() >= limits_.maxRecords) {
        diagnostic = "persistent state record limit reached";
        return false;
    }
    records_[identity] = Record{
        .executionEnvironmentHash = executionEnvironmentHash,
        .evidence = *evidence,
    };
    return true;
}

bool XECPersistentState::restore(
    XECPersistentWorkloadIdentity identity,
    XECWorkloadKey runtimeKey,
    XECAdaptiveScheduler& scheduler,
    uint64_t executionEnvironmentHash,
    const XECPersistentRestorePolicy& policy,
    std::string& diagnostic) const {
    diagnostic.clear();
    if (!identity.valid() || identity.kind != runtimeKey.kind) {
        diagnostic = "persistent workload identity does not match runtime workload";
        return false;
    }
    const auto found = records_.find(identity);
    if (found == records_.end()) {
        diagnostic = "no persistent evidence exists for workload";
        return false;
    }

    auto evidence = found->second.evidence;
    capProfilerEvidence(evidence.profiler, policy.maxRestoredExecutions);
    const bool sameEnvironment =
        found->second.executionEnvironmentHash == executionEnvironmentHash;
    if (!sameEnvironment && !policy.allowCrossEnvironmentCosts) {
        evidence.costs.executionSamples.clear();
        evidence.costs.compilationSamples.clear();
    }

    if (!scheduler.restoreEvidence(runtimeKey, evidence,
                                   policy.maxRestoredCostSamples)) {
        diagnostic = "adaptive scheduler rejected persistent evidence";
        return false;
    }
    return true;
}

bool XECPersistentState::erase(XECPersistentWorkloadIdentity identity) {
    return records_.erase(identity) != 0;
}

void XECPersistentState::clear() {
    records_.clear();
}

XECPersistentStateSnapshot XECPersistentState::snapshot() const {
    XECPersistentStateSnapshot result{.recordCount = records_.size()};
    for (const auto& [identity, record] : records_) {
        (void)identity;
        result.executionSampleCount += record.evidence.costs.executionSamples.size();
        result.compilationSampleCount += record.evidence.costs.compilationSamples.size();
    }
    return result;
}

bool XECPersistentState::serialize(std::vector<std::byte>& blob,
                                   std::string& diagnostic) const {
    diagnostic.clear();
    blob.clear();
    try {
        std::vector<const std::pair<const XECPersistentWorkloadIdentity, Record>*> ordered;
        ordered.reserve(records_.size());
        for (const auto& entry : records_) ordered.push_back(&entry);
        std::sort(ordered.begin(), ordered.end(), [](const auto* lhs, const auto* rhs) {
            return identityLess(lhs->first, rhs->first);
        });

        for (const auto byte : kMagic) appendU8(blob, byte);
        appendU32(blob, kXECPersistentStateFormatVersion);
        appendU32(blob, static_cast<uint32_t>(ordered.size()));

        for (const auto* entry : ordered) {
            const auto& identity = entry->first;
            const auto& record = entry->second;
            if (record.evidence.costs.executionSamples.size() >
                    limits_.maxExecutionSamplesPerRecord ||
                record.evidence.costs.compilationSamples.size() >
                    limits_.maxCompilationSamplesPerRecord) {
                diagnostic = "persistent record exceeds serialization limits";
                blob.clear();
                return false;
            }

            appendU8(blob, static_cast<uint8_t>(identity.kind));
            appendU64(blob, identity.contentHash);
            appendU64(blob, identity.domainHash);
            appendU32(blob, identity.semanticVersion);
            appendU64(blob, record.executionEnvironmentHash);

            const auto& profiler = record.evidence.profiler;
            appendU64(blob, profiler.executionCount);
            appendU64(blob, profiler.executedInstructions);
            appendU64(blob, profiler.cpuExecutions);
            appendU64(blob, profiler.metalExecutions);
            appendU64(blob, static_cast<uint64_t>(profiler.maximumReadyContexts));

            appendU32(blob, static_cast<uint32_t>(
                record.evidence.costs.executionSamples.size()));
            for (const auto& sample : record.evidence.costs.executionSamples) {
                appendU8(blob, static_cast<uint8_t>(sample.variant));
                appendU8(blob, static_cast<uint8_t>(sample.submissionBackend));
                appendU32(blob, sample.contextBucket);
                appendU64(blob, sample.samples);
                appendDouble(blob, sample.estimatedBatchNanoseconds);
                appendDouble(blob, sample.estimatedSubmissionNanoseconds);
                appendDouble(blob, sample.estimatedQueueNanoseconds);
                appendDouble(blob, sample.estimatedGPUNanoseconds);
                appendU64(blob, sample.bestBatchNanoseconds);
            }

            appendU32(blob, static_cast<uint32_t>(
                record.evidence.costs.compilationSamples.size()));
            for (const auto& sample : record.evidence.costs.compilationSamples) {
                appendU8(blob, static_cast<uint8_t>(sample.variant));
                appendU64(blob, sample.samples);
                appendDouble(blob, sample.estimatedNanoseconds);
            }

            if (blob.size() > limits_.maxBlobBytes - sizeof(uint64_t)) {
                diagnostic = "persistent state exceeds blob size limit";
                blob.clear();
                return false;
            }
        }

        const uint64_t checksum = fnv1a(blob);
        appendU64(blob, checksum);
        if (blob.size() > limits_.maxBlobBytes) {
            diagnostic = "persistent state exceeds blob size limit";
            blob.clear();
            return false;
        }
        return true;
    } catch (...) {
        diagnostic = "allocation failure while serializing persistent state";
        blob.clear();
        return false;
    }
}

bool XECPersistentState::deserialize(
    std::span<const std::byte> blob,
    XECPersistentState& state,
    std::string& diagnostic,
    XECPersistentStateLimits limits) {
    diagnostic.clear();
    if (blob.size() < 4 + 4 + 4 + 8 || blob.size() > limits.maxBlobBytes) {
        diagnostic = "persistent state blob size is invalid";
        return false;
    }

    const size_t payloadSize = blob.size() - sizeof(uint64_t);
    Reader checksumReader{blob.subspan(payloadSize)};
    uint64_t storedChecksum = 0;
    if (!checksumReader.readU64(storedChecksum) ||
        fnv1a(blob.first(payloadSize)) != storedChecksum) {
        diagnostic = "persistent state checksum mismatch";
        return false;
    }

    Reader reader{blob.first(payloadSize)};
    for (const auto expected : kMagic) {
        uint8_t byte = 0;
        if (!reader.readU8(byte) || byte != expected) {
            diagnostic = "persistent state magic is invalid";
            return false;
        }
    }
    uint32_t version = 0;
    uint32_t recordCount = 0;
    if (!reader.readU32(version) || version != kXECPersistentStateFormatVersion ||
        !reader.readU32(recordCount) || recordCount > limits.maxRecords) {
        diagnostic = "persistent state header is unsupported";
        return false;
    }

    XECPersistentState parsed(limits);
    try {
        for (uint32_t index = 0; index < recordCount; ++index) {
            uint8_t kindByte = 0;
            XECPersistentWorkloadIdentity identity;
            uint64_t environmentHash = 0;
            if (!reader.readU8(kindByte) ||
                !reader.readU64(identity.contentHash) ||
                !reader.readU64(identity.domainHash) ||
                !reader.readU32(identity.semanticVersion) ||
                !reader.readU64(environmentHash)) {
                diagnostic = "persistent state record is truncated";
                return false;
            }
            identity.kind = static_cast<XECWorkloadKind>(kindByte);
            if (!validKind(identity.kind) || !identity.valid() ||
                parsed.records_.contains(identity)) {
                diagnostic = "persistent state contains an invalid or duplicate identity";
                return false;
            }

            XECAdaptiveSchedulerEvidence evidence;
            uint64_t readyContexts = 0;
            if (!reader.readU64(evidence.profiler.executionCount) ||
                !reader.readU64(evidence.profiler.executedInstructions) ||
                !reader.readU64(evidence.profiler.cpuExecutions) ||
                !reader.readU64(evidence.profiler.metalExecutions) ||
                !reader.readU64(readyContexts) ||
                readyContexts > std::numeric_limits<size_t>::max()) {
                diagnostic = "persistent profiler evidence is invalid";
                return false;
            }
            evidence.profiler.maximumReadyContexts = static_cast<size_t>(readyContexts);

            uint32_t executionCount = 0;
            if (!reader.readU32(executionCount) ||
                executionCount > limits.maxExecutionSamplesPerRecord) {
                diagnostic = "persistent execution sample count exceeds limits";
                return false;
            }
            evidence.costs.executionSamples.reserve(executionCount);
            for (uint32_t sampleIndex = 0; sampleIndex < executionCount; ++sampleIndex) {
                uint8_t variantByte = 0;
                uint8_t backendByte = 0;
                XECCostEvidenceSample sample;
                if (!reader.readU8(variantByte) || !reader.readU8(backendByte) ||
                    !reader.readU32(sample.contextBucket) ||
                    !reader.readU64(sample.samples) ||
                    !reader.readDouble(sample.estimatedBatchNanoseconds) ||
                    !reader.readDouble(sample.estimatedSubmissionNanoseconds) ||
                    !reader.readDouble(sample.estimatedQueueNanoseconds) ||
                    !reader.readDouble(sample.estimatedGPUNanoseconds) ||
                    !reader.readU64(sample.bestBatchNanoseconds)) {
                    diagnostic = "persistent execution sample is invalid";
                    return false;
                }
                sample.variant = static_cast<XECBackendVariant>(variantByte);
                sample.submissionBackend =
                    static_cast<XECSubmissionBackend>(backendByte);
                if (!validVariant(sample.variant) || !validBackend(sample.submissionBackend) ||
                    sample.contextBucket == 0 || sample.samples == 0 ||
                    sample.estimatedBatchNanoseconds == 0.0 ||
                    ((sample.variant == XECBackendVariant::CPU) !=
                     (sample.submissionBackend == XECSubmissionBackend::CPU))) {
                    diagnostic = "persistent execution sample has invalid semantics";
                    return false;
                }
                evidence.costs.executionSamples.push_back(sample);
            }

            uint32_t compilationCount = 0;
            if (!reader.readU32(compilationCount) ||
                compilationCount > limits.maxCompilationSamplesPerRecord) {
                diagnostic = "persistent compilation sample count exceeds limits";
                return false;
            }
            evidence.costs.compilationSamples.reserve(compilationCount);
            for (uint32_t sampleIndex = 0; sampleIndex < compilationCount; ++sampleIndex) {
                uint8_t variantByte = 0;
                XECCompilationEvidenceSample sample;
                if (!reader.readU8(variantByte) ||
                    !reader.readU64(sample.samples) ||
                    !reader.readDouble(sample.estimatedNanoseconds)) {
                    diagnostic = "persistent compilation sample is invalid";
                    return false;
                }
                sample.variant = static_cast<XECBackendVariant>(variantByte);
                if (!validVariant(sample.variant) ||
                    sample.variant == XECBackendVariant::CPU ||
                    sample.samples == 0 || sample.estimatedNanoseconds == 0.0) {
                    diagnostic = "persistent compilation sample has invalid semantics";
                    return false;
                }
                evidence.costs.compilationSamples.push_back(sample);
            }

            parsed.records_.emplace(identity, Record{
                .executionEnvironmentHash = environmentHash,
                .evidence = std::move(evidence),
            });
        }
    } catch (...) {
        diagnostic = "allocation failure while parsing persistent state";
        return false;
    }

    if (reader.offset != payloadSize) {
        diagnostic = "persistent state has trailing payload bytes";
        return false;
    }
    state = std::move(parsed);
    return true;
}

}  // namespace mosaic::exec
