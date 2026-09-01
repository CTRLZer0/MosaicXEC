/*
 * MosaicXEC — persistent XIR translation image
 * Copyright (C) 2026 Mosaic contributors.
 * License: GNU Affero General Public License v3.0
 * SPDX-License-Identifier: AGPL-3.0-only
 */
#include <mosaic/exec/XECTranslationImage.h>

#include <algorithm>
#include <limits>
#include <unordered_map>
#include <utility>

namespace mosaic::exec {
namespace {

constexpr uint8_t kMagic[4] = {'X', 'E', 'T', 'I'};

[[nodiscard]] uint64_t fnv1a(std::span<const std::byte> bytes) noexcept {
    uint64_t hash = 1469598103934665603ULL;
    for (const auto byte : bytes) {
        hash ^= static_cast<uint8_t>(byte);
        hash *= 1099511628211ULL;
    }
    return hash;
}

[[nodiscard]] bool blockIdentityValid(
    const XECPersistentWorkloadIdentity& identity) noexcept {
    return identity.kind == XECWorkloadKind::Block && identity.valid();
}

[[nodiscard]] bool identityLess(const XECPersistentWorkloadIdentity& lhs,
                                const XECPersistentWorkloadIdentity& rhs) noexcept {
    if (lhs.kind != rhs.kind)
        return static_cast<uint8_t>(lhs.kind) < static_cast<uint8_t>(rhs.kind);
    if (lhs.contentHash != rhs.contentHash) return lhs.contentHash < rhs.contentHash;
    if (lhs.sourceIdentityHash != rhs.sourceIdentityHash)
        return lhs.sourceIdentityHash < rhs.sourceIdentityHash;
    if (lhs.domainHash != rhs.domainHash) return lhs.domainHash < rhs.domainHash;
    return lhs.semanticVersion < rhs.semanticVersion;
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

void appendIdentity(std::vector<std::byte>& out,
                    const XECPersistentWorkloadIdentity& identity) {
    appendU8(out, static_cast<uint8_t>(identity.kind));
    appendU64(out, identity.contentHash);
    appendU64(out, identity.sourceIdentityHash);
    appendU64(out, identity.domainHash);
    appendU32(out, identity.semanticVersion);
}

void appendInstruction(std::vector<std::byte>& out,
                       const XIRInstruction& instruction) {
    appendU32(out, instruction.opcode);
    appendU32(out, instruction.destination);
    appendU32(out, instruction.source0);
    appendU32(out, instruction.source1);
    appendU64(out, instruction.immediate);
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

    [[nodiscard]] bool readIdentity(XECPersistentWorkloadIdentity& identity) {
        uint8_t kind = 0;
        if (!readU8(kind) || !readU64(identity.contentHash) ||
            !readU64(identity.sourceIdentityHash) ||
            !readU64(identity.domainHash) || !readU32(identity.semanticVersion))
            return false;
        identity.kind = static_cast<XECWorkloadKind>(kind);
        return blockIdentityValid(identity);
    }

    [[nodiscard]] bool readInstruction(XIRInstruction& instruction) {
        return readU32(instruction.opcode) &&
               readU32(instruction.destination) &&
               readU32(instruction.source0) &&
               readU32(instruction.source1) &&
               readU64(instruction.immediate);
    }
};

}  // namespace

XECTranslationImage::XECTranslationImage(XECTranslationImageLimits limits)
    : limits_(limits) {
    if (limits_.maxBlocks == 0) limits_.maxBlocks = 1;
    if (limits_.maxInstructions == 0) limits_.maxInstructions = 1;
    if (limits_.maxBlobBytes < 64) limits_.maxBlobBytes = 64;
    entries_.reserve(std::min<size_t>(limits_.maxBlocks, 1024));
}

bool XECTranslationImage::capture(
    std::span<const XECPersistentBlockBinding> bindings,
    const XECTranslationCache& cache,
    std::string& diagnostic) {
    diagnostic.clear();
    if (bindings.empty()) {
        diagnostic = "translation image capture requires at least one binding";
        return false;
    }

    try {
        std::unordered_map<XECBlockKey, XECPersistentWorkloadIdentity,
                           XECBlockKeyHash> runtimeToStable;
        std::unordered_map<XECPersistentWorkloadIdentity, XECBlockKey,
                           XECPersistentWorkloadIdentityHash> stableToRuntime;
        runtimeToStable.reserve(bindings.size());
        stableToRuntime.reserve(bindings.size());

        for (const auto& binding : bindings) {
            if (!blockIdentityValid(binding.identity)) {
                diagnostic = "translation binding contains an invalid block identity";
                return false;
            }
            if (!runtimeToStable.emplace(binding.runtimeBlock, binding.identity).second ||
                !stableToRuntime.emplace(binding.identity, binding.runtimeBlock).second) {
                diagnostic = "translation bindings are not one-to-one";
                return false;
            }
        }

        std::unordered_map<XECPersistentWorkloadIdentity, Entry,
                           XECPersistentWorkloadIdentityHash> pending;
        pending.reserve(bindings.size());
        size_t pendingInstructions = 0;

        for (const auto& binding : bindings) {
            const auto translation = cache.find(binding.runtimeBlock);
            if (!translation) {
                diagnostic = "translation binding has no runtime cache entry";
                return false;
            }
            if (translation->contentHash != binding.identity.contentHash ||
                XECTranslationCache::hashXIR(translation->instructions) !=
                    binding.identity.contentHash ||
                !validateXIR(translation->instructions).valid()) {
                diagnostic = "translation cache entry does not match persistent identity";
                return false;
            }

            Entry entry;
            entry.instructions = translation->instructions;
            if (translation->metadata.fallthroughGuestAddress != 0) {
                const XECBlockKey fallthrough{
                    .guestAddress = translation->metadata.fallthroughGuestAddress,
                    .generation = binding.runtimeBlock.generation,
                };
                const auto stable = runtimeToStable.find(fallthrough);
                if (stable != runtimeToStable.end()) {
                    entry.hasFallthrough = true;
                    entry.fallthrough = stable->second;
                }
            }

            if (entry.instructions.size() > limits_.maxInstructions ||
                pendingInstructions > limits_.maxInstructions - entry.instructions.size()) {
                diagnostic = "translation image instruction capacity reached";
                return false;
            }
            pendingInstructions += entry.instructions.size();
            pending.emplace(binding.identity, std::move(entry));
        }

        size_t replacedInstructions = 0;
        size_t newEntries = 0;
        for (const auto& [identity, entry] : pending) {
            (void)entry;
            const auto existing = entries_.find(identity);
            if (existing == entries_.end())
                ++newEntries;
            else
                replacedInstructions += existing->second.instructions.size();
        }
        if (entries_.size() > limits_.maxBlocks ||
            newEntries > limits_.maxBlocks - entries_.size()) {
            diagnostic = "translation image block capacity reached";
            return false;
        }
        if (replacedInstructions > instructionCount_) {
            diagnostic = "translation image accounting is inconsistent";
            return false;
        }
        const size_t retainedInstructions = instructionCount_ - replacedInstructions;
        if (retainedInstructions > limits_.maxInstructions ||
            pendingInstructions > limits_.maxInstructions - retainedInstructions) {
            diagnostic = "translation image instruction capacity reached";
            return false;
        }

        for (auto& [identity, entry] : pending)
            entries_.insert_or_assign(identity, std::move(entry));
        instructionCount_ = retainedInstructions + pendingInstructions;
        return true;
    } catch (...) {
        diagnostic = "allocation failure while capturing translation image";
        return false;
    }
}

size_t XECTranslationImage::restore(
    std::span<const XECPersistentBlockBinding> bindings,
    XECTranslationCache& cache,
    std::string& diagnostic) const {
    diagnostic.clear();
    if (cache.snapshot().blockCount != 0) {
        diagnostic = "translation image restore requires an empty runtime cache";
        return 0;
    }

    try {
        std::unordered_map<XECPersistentWorkloadIdentity, XECBlockKey,
                           XECPersistentWorkloadIdentityHash> current;
        current.reserve(bindings.size());
        for (const auto& binding : bindings) {
            if (!blockIdentityValid(binding.identity) ||
                !current.emplace(binding.identity, binding.runtimeBlock).second) {
                diagnostic = "translation restore bindings are invalid or duplicated";
                return 0;
            }
        }

        size_t selectedBlocks = 0;
        size_t selectedInstructions = 0;
        for (const auto& [identity, entry] : entries_) {
            if (!current.contains(identity)) continue;
            if (XECTranslationCache::hashXIR(entry.instructions) != identity.contentHash ||
                !validateXIR(entry.instructions).valid()) {
                diagnostic = "persistent translation image failed XIR validation";
                return 0;
            }
            ++selectedBlocks;
            if (entry.instructions.size() > cache.limits().maxInstructions ||
                selectedInstructions > cache.limits().maxInstructions -
                                       entry.instructions.size()) {
                diagnostic = "runtime translation cache cannot hold restored image";
                return 0;
            }
            selectedInstructions += entry.instructions.size();
        }
        if (selectedBlocks > cache.limits().maxBlocks) {
            diagnostic = "runtime translation cache cannot hold restored image";
            return 0;
        }

        size_t restored = 0;
        for (const auto& [identity, entry] : entries_) {
            const auto runtime = current.find(identity);
            if (runtime == current.end()) continue;

            XIRTranslationMetadata metadata{};
            if (entry.hasFallthrough) {
                const auto fallthrough = current.find(entry.fallthrough);
                if (fallthrough != current.end())
                    metadata.fallthroughGuestAddress = fallthrough->second.guestAddress;
            }
            if (!cache.insert(runtime->second, entry.instructions, diagnostic, metadata)) {
                cache.clear();
                if (diagnostic.empty())
                    diagnostic = "runtime translation cache rejected restored entry";
                return 0;
            }
            ++restored;
        }
        return restored;
    } catch (...) {
        cache.clear();
        diagnostic = "allocation failure while restoring translation image";
        return 0;
    }
}

bool XECTranslationImage::erase(XECPersistentWorkloadIdentity identity) {
    const auto found = entries_.find(identity);
    if (found == entries_.end()) return false;
    instructionCount_ -= found->second.instructions.size();
    entries_.erase(found);
    return true;
}

void XECTranslationImage::clear() {
    entries_.clear();
    instructionCount_ = 0;
}

XECTranslationImageSnapshot XECTranslationImage::snapshot() const noexcept {
    return {
        .blockCount = entries_.size(),
        .instructionCount = instructionCount_,
    };
}

bool XECTranslationImage::serialize(std::vector<std::byte>& blob,
                                    std::string& diagnostic) const {
    diagnostic.clear();
    blob.clear();
    try {
        std::vector<const std::pair<const XECPersistentWorkloadIdentity, Entry>*> ordered;
        ordered.reserve(entries_.size());
        for (const auto& entry : entries_) ordered.push_back(&entry);
        std::sort(ordered.begin(), ordered.end(), [](const auto* lhs, const auto* rhs) {
            return identityLess(lhs->first, rhs->first);
        });
        if (ordered.size() > std::numeric_limits<uint32_t>::max()) {
            diagnostic = "translation image exceeds format block count";
            return false;
        }

        for (const auto byte : kMagic) appendU8(blob, byte);
        appendU32(blob, kXECTranslationImageFormatVersion);
        appendU32(blob, static_cast<uint32_t>(ordered.size()));

        for (const auto* item : ordered) {
            appendIdentity(blob, item->first);
            appendU8(blob, item->second.hasFallthrough ? 1U : 0U);
            if (item->second.hasFallthrough)
                appendIdentity(blob, item->second.fallthrough);
            if (item->second.instructions.size() >
                std::numeric_limits<uint32_t>::max()) {
                diagnostic = "translation entry exceeds format instruction count";
                blob.clear();
                return false;
            }
            appendU32(blob, static_cast<uint32_t>(item->second.instructions.size()));
            for (const auto& instruction : item->second.instructions)
                appendInstruction(blob, instruction);

            if (blob.size() > limits_.maxBlobBytes - sizeof(uint64_t)) {
                diagnostic = "translation image exceeds blob size limit";
                blob.clear();
                return false;
            }
        }

        appendU64(blob, fnv1a(blob));
        if (blob.size() > limits_.maxBlobBytes) {
            diagnostic = "translation image exceeds blob size limit";
            blob.clear();
            return false;
        }
        return true;
    } catch (...) {
        diagnostic = "allocation failure while serializing translation image";
        blob.clear();
        return false;
    }
}

bool XECTranslationImage::deserialize(
    std::span<const std::byte> blob,
    XECTranslationImage& image,
    std::string& diagnostic,
    XECTranslationImageLimits limits) {
    diagnostic.clear();
    if (limits.maxBlocks == 0) limits.maxBlocks = 1;
    if (limits.maxInstructions == 0) limits.maxInstructions = 1;
    if (limits.maxBlobBytes < 64) limits.maxBlobBytes = 64;
    if (blob.size() < 4 + 4 + 4 + 8 || blob.size() > limits.maxBlobBytes) {
        diagnostic = "translation image blob size is invalid";
        return false;
    }

    const size_t payloadSize = blob.size() - sizeof(uint64_t);
    Reader checksumReader{blob.subspan(payloadSize)};
    uint64_t storedChecksum = 0;
    if (!checksumReader.readU64(storedChecksum) ||
        fnv1a(blob.first(payloadSize)) != storedChecksum) {
        diagnostic = "translation image checksum mismatch";
        return false;
    }

    Reader reader{blob.first(payloadSize)};
    for (const auto expected : kMagic) {
        uint8_t byte = 0;
        if (!reader.readU8(byte) || byte != expected) {
            diagnostic = "translation image magic is invalid";
            return false;
        }
    }
    uint32_t version = 0;
    uint32_t blockCount = 0;
    if (!reader.readU32(version) || version != kXECTranslationImageFormatVersion ||
        !reader.readU32(blockCount) || blockCount > limits.maxBlocks) {
        diagnostic = "translation image header is unsupported";
        return false;
    }

    XECTranslationImage parsed(limits);
    try {
        for (uint32_t index = 0; index < blockCount; ++index) {
            XECPersistentWorkloadIdentity identity;
            if (!reader.readIdentity(identity) || parsed.entries_.contains(identity)) {
                diagnostic = "translation image contains invalid or duplicate identity";
                return false;
            }

            uint8_t hasFallthrough = 0;
            if (!reader.readU8(hasFallthrough) || hasFallthrough > 1U) {
                diagnostic = "translation image fallthrough flag is invalid";
                return false;
            }
            Entry entry;
            entry.hasFallthrough = hasFallthrough != 0;
            if (entry.hasFallthrough && !reader.readIdentity(entry.fallthrough)) {
                diagnostic = "translation image fallthrough identity is invalid";
                return false;
            }

            uint32_t instructionCount = 0;
            if (!reader.readU32(instructionCount) || instructionCount == 0 ||
                instructionCount > limits.maxInstructions ||
                parsed.instructionCount_ > limits.maxInstructions - instructionCount) {
                diagnostic = "translation image instruction count exceeds limits";
                return false;
            }
            entry.instructions.resize(instructionCount);
            for (auto& instruction : entry.instructions) {
                if (!reader.readInstruction(instruction)) {
                    diagnostic = "translation image instruction stream is truncated";
                    return false;
                }
            }
            if (!validateXIR(entry.instructions).valid() ||
                XECTranslationCache::hashXIR(entry.instructions) != identity.contentHash) {
                diagnostic = "translation image XIR content failed validation";
                return false;
            }

            parsed.instructionCount_ += entry.instructions.size();
            parsed.entries_.emplace(identity, std::move(entry));
        }
    } catch (...) {
        diagnostic = "allocation failure while parsing translation image";
        return false;
    }

    if (reader.offset != payloadSize) {
        diagnostic = "translation image has trailing payload bytes";
        return false;
    }
    image = std::move(parsed);
    return true;
}

}  // namespace mosaic::exec
